#include "client.hpp"

#include <algorithm>
#include <cmath>

namespace sa {

namespace {
using ms = std::chrono::milliseconds;
constexpr int kKeepaliveMs = 250;
}  // namespace

Client::Client(const Config& cfg)
    : cfg_(cfg),
      transport_(cfg.conditioner),
      rng_(cfg.seed * 0x9E3779B97F4A7C15ULL + 12345),
      history_(kSnapshotRing) {}

void Client::send_raw(const std::vector<uint8_t>& p) {
  if (blackhole_) return;
  transport_.send_to(cfg_.server, p);
}

void Client::go_disconnected(Clock::time_point now, int retry_ms) {
  state_ = State::Disconnected;
  conn_.reset();
  joined_ = false;
  player_id_ = 0;
  next_attempt_ = now + ms(retry_ms);
  pred_.reset();
  interp_.clear();
  for (auto& h : history_) h.tick = 0;
  acked_tick_ = 0;
  latest_tick_ = 0;
  latest_vis_ = VisibleSet{};
  render_init_ = false;
}

void Client::disconnect() {
  if (conn_) send_raw(make_disconnect(conn_->session()));
  go_disconnected(Clock::now(), 100000000);  // stay down
}

void Client::queue_join() {
  std::vector<uint8_t> d;
  ByteWriter w(d);
  w.str8(cfg_.name);
  w.u64(resume_key_);
  conn_->queue_reliable(static_cast<uint8_t>(RelType::JoinGame), std::move(d));
}

void Client::update(Clock::time_point now) {
  if (!started_) {
    started_ = true;
    last_update_ = now;
    next_attempt_ = now;
  }
  const double dt_sec = std::chrono::duration<double>(now - last_update_).count();
  last_update_ = now;
  if (render_init_) render_tick_ += dt_sec * kTickHz;

  transport_.flush();
  std::vector<uint8_t> buf;
  Endpoint from;
  while (transport_.recv_from(buf, from)) {
    if (blackhole_ || from != cfg_.server) continue;
    handle(buf, now);
  }

  const auto tick_dt = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(kTickDt));
  switch (state_) {
    case State::Disconnected:
      if (now >= next_attempt_) {
        nonce_ = rng_();
        state_ = State::Requesting;
        hs_start_ = now;
        next_resend_ = now;
      }
      break;
    case State::Requesting:
    case State::Challenged:
      if (now - hs_start_ > std::chrono::seconds(5)) {
        go_disconnected(now, 500);
        break;
      }
      if (now >= next_resend_) {
        send_raw(state_ == State::Requesting ? make_connect_request(nonce_)
                                             : make_connect_response(nonce_, token_));
        next_resend_ = now + ms(200);
      }
      break;
    case State::Connected:
      if (conn_->timed_out(now, cfg_.timeout_ms)) {
        ++stats_.reconnects;
        go_disconnected(now, 100);
        break;
      }
      if (now - next_tick_ > 5 * tick_dt) next_tick_ = now;
      while (now >= next_tick_) {
        tick(now);
        next_tick_ += tick_dt;
      }
      break;
  }
}

void Client::handle(const std::vector<uint8_t>& buf, Clock::time_point now) {
  ByteReader r(buf.data(), buf.size());
  PacketType type;
  if (!read_outer(r, type)) return;
  switch (type) {
    case PacketType::Challenge: {
      if (state_ != State::Requesting) return;
      const uint64_t nonce = r.u64();
      const uint64_t token = r.u64();
      if (!r.ok() || nonce != nonce_) return;
      token_ = token;
      state_ = State::Challenged;
      send_raw(make_connect_response(nonce_, token_));
      next_resend_ = now + ms(200);
      break;
    }
    case PacketType::ConnectAccept: {
      if (state_ != State::Challenged && state_ != State::Requesting) return;
      const uint64_t nonce = r.u64();
      const uint32_t session = r.u32();
      if (!r.ok() || nonce != nonce_) return;
      conn_ = std::make_unique<Connection>(session, cfg_.server, now);
      state_ = State::Connected;
      next_tick_ = now;
      queue_join();
      break;
    }
    case PacketType::ConnectDenied: {
      const uint64_t nonce = r.u64();
      if (!r.ok() || nonce != nonce_) return;
      if (state_ == State::Requesting || state_ == State::Challenged) go_disconnected(now, 500);
      break;
    }
    case PacketType::Data: {
      if (state_ != State::Connected) return;
      const uint32_t session = r.u32();
      if (!r.ok() || session != conn_->session()) return;
      std::vector<Connection::Incoming> delivered;
      if (!conn_->on_packet(r, now, delivered)) return;
      for (const auto& m : delivered) handle_reliable(m);
      const uint8_t kind = r.u8();
      if (r.ok() && kind == static_cast<uint8_t>(PayloadKind::Snapshot)) handle_snapshot(r);
      break;
    }
    case PacketType::Disconnect: {
      if (state_ != State::Connected) return;
      const uint32_t session = r.u32();
      if (r.ok() && session == conn_->session()) go_disconnected(now, 100);
      break;
    }
    default:
      break;
  }
}

void Client::handle_reliable(const Connection::Incoming& m) {
  ByteReader r(m.data.data(), m.data.size());
  switch (static_cast<RelType>(m.type)) {
    case RelType::Joined: {
      const uint16_t id = r.u16();
      const uint64_t key = r.u64();
      if (!r.ok()) return;
      player_id_ = id;
      resume_key_ = key;
      joined_ = true;
      pred_.reset();
      interp_.clear();
      for (auto& h : history_) h.tick = 0;
      acked_tick_ = 0;
      latest_tick_ = 0;
      latest_vis_ = VisibleSet{};
      break;
    }
    case RelType::Died: {
      ++stats_.deaths;
      joined_ = false;
      player_id_ = 0;
      resume_key_ = 0;
      pred_.reset();
      queue_join();  // respawn
      break;
    }
    case RelType::PlayerInfo: {
      const uint16_t id = r.u16();
      std::string name = r.str8();
      if (r.ok()) names_[id] = std::move(name);
      break;
    }
    case RelType::PlayerLeft: {
      const uint16_t id = r.u16();
      if (r.ok()) names_.erase(id);
      break;
    }
    default:
      break;
  }
}

void Client::handle_snapshot(ByteReader& r) {
  SnapshotHeader h;
  if (!decode_snapshot_header(r, h)) {
    ++stats_.malformed;
    return;
  }
  if (!joined_) return;

  const VisibleSet* base = nullptr;
  if (h.baseline_tick != 0) {
    const Hist& bh = history_[h.baseline_tick % kSnapshotRing];
    if (bh.tick != h.baseline_tick) {
      ++stats_.no_baseline;
      acked_tick_ = 0;  // ask the server for a full snapshot
      return;
    }
    base = &bh.vis;
  }
  VisibleSet vis;
  if (!decode_snapshot_body(r, base, vis)) {
    ++stats_.malformed;
    return;
  }

  Hist& slot = history_[h.tick % kSnapshotRing];
  slot.tick = h.tick;
  slot.vis = vis;
  acked_tick_ = std::max(acked_tick_, h.tick);
  ++stats_.snapshots_applied;
  if (h.baseline_tick == 0) ++stats_.full_snapshots;
  interp_.push(h.tick, vis);

  if (h.tick <= latest_tick_) return;  // older than what we already have: baseline only
  latest_tick_ = h.tick;
  latest_vis_ = vis;

  // Interpolation clock: stay kInterpDelayTicks behind the newest snapshot,
  // nudging gently (hard snap only when far off).
  const double target = static_cast<double>(h.tick) - kInterpDelayTicks;
  if (!render_init_) {
    render_tick_ = target;
    render_init_ = true;
  } else {
    const double e = target - render_tick_;
    if (std::fabs(e) > 3.0) render_tick_ = target;
    else render_tick_ += 0.1 * e;
  }

  // Reconciliation against our own authoritative state.
  for (const PlayerQ& p : vis.players) {
    if (p.id != player_id_) continue;
    const bool was_valid = pred_.state().valid;
    const float err = pred_.reconcile(dequantize(p.x), dequantize(p.y), dequantize(p.r),
                                      h.last_input_seq);
    if (!was_valid) {
      target_x_ = pred_.state().x;
      target_y_ = pred_.state().y;
    } else {
      ++stats_.reconciliations;
      stats_.sum_error += err;
      stats_.max_error = std::max(stats_.max_error, static_cast<double>(err));
    }
    break;
  }
}

void Client::send_packet(bool with_input, Clock::time_point now) {
  std::vector<uint8_t> p;
  p.reserve(128);
  ByteWriter w(p);
  conn_->write_header(w, now);
  if (with_input) {
    w.u8(static_cast<uint8_t>(PayloadKind::Input));
    w.u32(acked_tick_);
    const auto& pend = pred_.pending();
    const size_t n = std::min(pend.size(), kMaxInputsPerPacket);
    w.u8(static_cast<uint8_t>(n));
    for (size_t i = pend.size() - n; i < pend.size(); ++i) {
      w.u32(pend[i].seq);
      w.u16(pend[i].tx);
      w.u16(pend[i].ty);
      w.u32(pend[i].view_tick);
      w.u8(pend[i].view_frac);
    }
  } else {
    w.u8(static_cast<uint8_t>(PayloadKind::None));
  }
  send_raw(p);
}

void Client::tick(Clock::time_point now) {
  if (joined_ && pred_.state().valid) {
    InputCmd c;
    c.seq = ++input_seq_;
    c.tx = quantize(target_x_);
    c.ty = quantize(target_y_);
    if (render_init_ && render_tick_ >= 1.0) {
      const double fl = std::floor(render_tick_);
      c.view_tick = static_cast<uint32_t>(fl);
      c.view_frac = static_cast<uint8_t>(std::min(255.0, (render_tick_ - fl) * 256.0));
    }
    pred_.apply_input(c);
    send_packet(true, now);
  } else if (conn_->reliable_due(now) || conn_->keepalive_due(now, kKeepaliveMs)) {
    send_packet(false, now);
  }
}

}  // namespace sa
