#include "server.hpp"

#include <algorithm>
#include <random>

namespace sa {

namespace {
constexpr int kBucketSeconds = 5;
constexpr int kKeepaliveMs = 250;
constexpr size_t kInQueue = 8192;
constexpr size_t kOutQueue = 16384;

SimConfig make_sim_config(const Server::Config& c) {
  SimConfig s;
  s.lag_compensation = c.lag_compensation;
  s.seed = c.seed;
  s.grace_ticks = static_cast<uint32_t>(c.grace_ms * kTickHz / 1000);
  return s;
}
}  // namespace

Server::Server(const Config& cfg)
    : cfg_(cfg),
      transport_(cfg.conditioner),
      in_q_(kInQueue),
      out_q_(kOutQueue),
      in_box_(in_q_),
      out_box_(out_q_),
      sim_(make_sim_config(cfg)),
      pool_(cfg.serialize_threads) {
  std::random_device rd;
  secret_.k0 = (static_cast<uint64_t>(rd()) << 32) | rd();
  secret_.k1 = (static_cast<uint64_t>(rd()) << 32) | rd();
}

Server::~Server() { stop(); }

bool Server::start() {
  if (running_.load()) return true;
  const bool manual = cfg_.memnet != nullptr;
  if (!(manual ? transport_.open_mem(*cfg_.memnet, cfg_.port) : transport_.open(cfg_.port))) {
    return false;
  }
  epoch_ = Clock::now();
  if (manual) {
    running_.store(true);
    return true;
  }
  tick_us_.reserve(200000);
  running_.store(true);
  io_thread_ = std::thread([this] { io_loop(); });
  sim_thread_ = std::thread([this] { sim_loop(); });
  return true;
}

void Server::stop() {
  if (!running_.exchange(false)) return;
  if (sim_thread_.joinable()) sim_thread_.join();
  if (io_thread_.joinable()) io_thread_.join();
}

bool Server::snapshot_at(uint32_t tick, WorldSnapshot& out) const {
  std::lock_guard<std::mutex> lk(pub_m_);
  for (const auto& s : published_) {
    if (s.tick == tick) {
      out = s;
      return true;
    }
  }
  return false;
}

uint64_t Server::bucket(Clock::time_point now) const {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(now - epoch_).count() / kBucketSeconds);
}

uint64_t Server::token_for(const Endpoint& ep, uint64_t nonce, uint64_t b) const {
  return make_challenge_token(secret_, ep.ip, ep.port, nonce, b);
}

// ---------------------------------------------------------------- I/O thread

void Server::io_loop() {
  auto next_service = Clock::now();
  while (running_.load()) {
    transport_.wait_readable(1);
    io_step(next_service);
  }
}

void Server::io_step(Clock::time_point& next_service) {
  Endpoint from;
  auto now = Clock::now();
  while (transport_.recv_from(io_buf_, from)) handle_datagram(io_buf_, from, now);
  in_box_.flush();
  drain_out(now);
  transport_.flush();
  now = Clock::now();
  if (now >= next_service) {
    service(now);
    next_service = now + std::chrono::milliseconds(5);
  }
}

void Server::pump() {
  if (!running_.load() || !cfg_.memnet) return;
  const auto dt = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(kTickDt));
  if (!manual_started_) {
    manual_started_ = true;
    io_next_service_ = sim_next_tick_ = Clock::now();
  }
  io_step(io_next_service_);
  auto now = Clock::now();
  if (now > sim_next_tick_ + 5 * dt) sim_next_tick_ = now;  // resynchronize after a stall
  while (now >= sim_next_tick_) {
    sim_step();
    sim_next_tick_ += dt;
  }
  io_step(io_next_service_);  // send the snapshots just produced
}

void Server::handle_datagram(const std::vector<uint8_t>& buf, const Endpoint& from,
                             Clock::time_point now) {
  ByteReader r(buf.data(), buf.size());
  PacketType type;
  if (!read_outer(r, type)) return;

  switch (type) {
    case PacketType::ConnectRequest: {
      // Requests are padded to 512 bytes so the (small) Challenge reply can
      // never amplify traffic towards a spoofed source address.
      if (buf.size() < kConnectRequestSize) return;
      const uint64_t nonce = r.u64();
      if (!r.ok()) return;
      transport_.send_to(from, make_challenge(nonce, token_for(from, nonce, bucket(now))));
      break;
    }
    case PacketType::ConnectResponse: {
      const uint64_t nonce = r.u64();
      const uint64_t token = r.u64();
      if (!r.ok()) return;
      auto it = by_addr_.find(from);
      if (it != by_addr_.end()) {
        auto pit = peers_.find(it->second);
        if (pit != peers_.end() && pit->second.nonce == nonce) {
          // Retransmitted response (our Accept was lost): answer again.
          transport_.send_to(from, make_connect_accept(nonce, pit->second.conn.session()));
          return;
        }
        drop_connection(it->second, true);  // same address reconnecting with a new nonce
      }
      const uint64_t b = bucket(now);
      const bool valid = token == token_for(from, nonce, b) ||
                         (b > 0 && token == token_for(from, nonce, b - 1));
      if (!valid) {
        transport_.send_to(from, make_connect_denied(nonce, DenyReason::BadToken));
        return;
      }
      if (peers_.size() >= cfg_.max_clients) {
        transport_.send_to(from, make_connect_denied(nonce, DenyReason::ServerFull));
        return;
      }
      static thread_local std::mt19937 rng{std::random_device{}()};
      uint32_t session;
      do {
        session = static_cast<uint32_t>(rng());
      } while (session == 0 || peers_.count(session) != 0);
      peers_.emplace(session, Peer{Connection(session, from, now), nonce});
      by_addr_[from] = session;
      conn_count_.store(peers_.size());
      transport_.send_to(from, make_connect_accept(nonce, session));
      break;
    }
    case PacketType::Data: {
      const uint32_t session = r.u32();
      if (!r.ok()) return;
      auto it = peers_.find(session);
      if (it == peers_.end() || it->second.conn.remote() != from) return;
      handle_data(it->second, r, now);
      break;
    }
    case PacketType::Disconnect: {
      const uint32_t session = r.u32();
      if (!r.ok()) return;
      auto it = peers_.find(session);
      if (it != peers_.end() && it->second.conn.remote() == from) drop_connection(session, false);
      break;
    }
    default:
      break;  // Challenge/Accept/Denied are client-bound; ignore.
  }
}

void Server::handle_data(Peer& peer, ByteReader& r, Clock::time_point now) {
  std::vector<Connection::Incoming> delivered;
  if (!peer.conn.on_packet(r, now, delivered)) return;
  const uint32_t session = peer.conn.session();

  for (auto& m : delivered) {
    ByteReader mr(m.data.data(), m.data.size());
    if (m.type == static_cast<uint8_t>(RelType::JoinGame)) {
      SimEvent ev;
      ev.kind = SimEvent::Join;
      ev.session = session;
      ev.name = mr.str8();
      ev.resume_key = mr.u64();
      if (mr.ok()) in_box_.send(std::move(ev));
    } else if (m.type == static_cast<uint8_t>(RelType::LeaveGame)) {
      SimEvent ev;
      ev.kind = SimEvent::Leave;
      ev.session = session;
      ev.park = false;
      in_box_.send(std::move(ev));
    }
  }

  const uint8_t kind = r.u8();
  if (!r.ok() || kind != static_cast<uint8_t>(PayloadKind::Input)) return;
  SimEvent ev;
  ev.kind = SimEvent::Input;
  ev.session = session;
  ev.ack_tick = r.u32();
  const uint8_t n = r.u8();
  if (!r.ok() || n > kMaxInputsPerPacket) return;
  for (uint8_t i = 0; i < n; ++i) {
    InputCmd& c = ev.inputs[i];
    c.seq = r.u32();
    c.tx = r.u16();
    c.ty = r.u16();
    c.view_tick = r.u32();
    c.view_frac = r.u8();
  }
  if (!r.ok()) return;
  ev.n_inputs = n;
  // Inputs are droppable (the client resends them redundantly); if the
  // simulation is behind, shed load rather than queue unbounded.
  if (!in_box_.try_send(std::move(ev))) dropped_inputs_.fetch_add(1);
}

void Server::drain_out(Clock::time_point now) {
  OutMsg m;
  while (out_q_.pop(m)) {
    auto it = peers_.find(m.session);
    if (it == peers_.end()) continue;
    Connection& c = it->second.conn;
    switch (m.kind) {
      case OutMsg::Reliable:
        if (!c.queue_reliable(m.rel_type, std::move(m.data))) {
          transport_.send_to(c.remote(), make_disconnect(c.session()));
          drop_connection(m.session, true);  // peer is not acking: window overflow
        }
        break;
      case OutMsg::Snapshot: {
        std::vector<uint8_t> p;
        p.reserve(m.data.size() + 64);
        ByteWriter w(p);
        c.write_header(w, now);
        w.u8(static_cast<uint8_t>(PayloadKind::Snapshot));
        w.bytes(m.data.data(), m.data.size());
        transport_.send_to(c.remote(), p);
        break;
      }
      case OutMsg::Kick:
        transport_.send_to(c.remote(), make_disconnect(c.session()));
        drop_connection(m.session, true);
        break;
    }
  }
}

void Server::service(Clock::time_point now) {
  std::vector<uint32_t> dead;
  for (auto& kv : peers_) {
    Connection& c = kv.second.conn;
    if (c.timed_out(now, cfg_.timeout_ms)) {
      dead.push_back(kv.first);
      continue;
    }
    if (c.reliable_due(now) || c.keepalive_due(now, kKeepaliveMs)) {
      std::vector<uint8_t> p;
      ByteWriter w(p);
      c.write_header(w, now);
      w.u8(static_cast<uint8_t>(PayloadKind::None));
      transport_.send_to(c.remote(), p);
    }
  }
  for (uint32_t s : dead) drop_connection(s, true);
}

void Server::drop_connection(uint32_t session, bool park) {
  auto it = peers_.find(session);
  if (it == peers_.end()) return;
  by_addr_.erase(it->second.conn.remote());
  peers_.erase(it);
  conn_count_.store(peers_.size());
  SimEvent ev;
  ev.kind = SimEvent::Leave;
  ev.session = session;
  ev.park = park;
  in_box_.send(std::move(ev));
}

// ---------------------------------------------------------- simulation thread

void Server::build_snapshot(const ClientView& c, const WorldSnapshot& cur, OutMsg& m) const {
  m.kind = OutMsg::Snapshot;
  m.session = c.session;
  m.data.clear();
  const VisibleSet vis = compute_visible(cur, c.player_id);

  VisibleSet base_vis;
  const VisibleSet* base = nullptr;
  uint32_t baseline = 0;
  if (c.acked_tick > 0 && c.acked_tick >= c.spawn_tick && c.acked_tick < cur.tick &&
      cur.tick - c.acked_tick <= kBaselineMaxAge) {
    if (const WorldSnapshot* bs = sim_.snapshot_at(c.acked_tick)) {
      base_vis = compute_visible(*bs, c.player_id);
      if (!base_vis.players.empty()) {
        base = &base_vis;
        baseline = c.acked_tick;
      }
    }
  }
  SnapshotHeader h;
  h.tick = cur.tick;
  h.baseline_tick = baseline;
  h.last_input_seq = c.last_input_seq;
  ByteWriter w(m.data);
  encode_snapshot(w, h, vis, base);
}

void Server::sim_step() {
  const auto t0 = Clock::now();

  SimEvent ev;
  while (in_q_.pop(ev)) {
    switch (ev.kind) {
      case SimEvent::Join:
        sim_.on_join(ev.session, ev.name, ev.resume_key, sim_outs_);
        break;
      case SimEvent::Leave:
        sim_.on_leave(ev.session, ev.park, sim_outs_);
        break;
      case SimEvent::Input:
        sim_.on_input(ev.session, ev.inputs, ev.n_inputs, ev.ack_tick);
        break;
    }
  }

  sim_.tick(sim_outs_);

  for (SimOut& o : sim_outs_) {
    OutMsg m;
    m.kind = o.kind == SimOut::Kick ? OutMsg::Kick : OutMsg::Reliable;
    m.session = o.session;
    m.rel_type = o.type;
    m.data = std::move(o.data);
    out_box_.send(std::move(m));
  }
  sim_outs_.clear();

  // Per-client snapshot serialization; the simulation is not mutated while
  // the pool runs, so concurrent reads of the snapshot ring are safe.
  sim_.clients(sim_clients_);
  sim_msgs_.resize(sim_clients_.size());
  const WorldSnapshot& cur = sim_.latest();
  pool_.parallel_for(sim_clients_.size(), [&](size_t b, size_t e) {
    for (size_t i = b; i < e; ++i) build_snapshot(sim_clients_[i], cur, sim_msgs_[i]);
  });
  for (OutMsg& m : sim_msgs_) out_box_.send(std::move(m));
  out_box_.flush();

  const auto t1 = Clock::now();
  const float us = std::chrono::duration<float, std::micro>(t1 - t0).count();
  last_tick_us_.store(us);
  if (!cfg_.memnet) {
    tick_us_.push_back(us);
    ticks_recorded_.store(tick_us_.size());
  }

  if (cfg_.publish_snapshots) {
    std::lock_guard<std::mutex> lk(pub_m_);
    published_.push_back(sim_.latest());
    if (published_.size() > kSnapshotRing) published_.pop_front();
  }
  tick_.store(sim_.tick_number());  // after publishing: current_tick() is always queryable
}

void Server::sim_loop() {
  const auto dt = std::chrono::duration_cast<Clock::duration>(
      std::chrono::duration<double>(kTickDt));
  auto next = Clock::now();

  while (running_.load()) {
    sim_step();

    // Fixed-rate pacing without drift; if we fall far behind, resynchronize
    // instead of bursting ticks.
    next += dt;
    const auto now = Clock::now();
    if (now > next + 5 * dt) next = now + dt;
#ifdef _WIN32
    // Windows sleep granularity is coarse: sleep most of the way, then spin.
    if (next - now > std::chrono::milliseconds(2)) {
      std::this_thread::sleep_until(next - std::chrono::milliseconds(2));
    }
    while (Clock::now() < next) std::this_thread::yield();
#else
    std::this_thread::sleep_until(next);
#endif
  }
}

}  // namespace sa
