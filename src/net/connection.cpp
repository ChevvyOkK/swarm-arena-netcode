#include "connection.hpp"

#include <algorithm>

namespace sa {

Connection::Connection(uint32_t session, const Endpoint& remote, Clock::time_point now)
    : session_(session), remote_(remote), last_recv_(now), last_send_(now) {}

bool Connection::register_remote(uint16_t seq) {
  if (!has_remote_) {
    has_remote_ = true;
    remote_latest_ = seq;
    remote_bits_ = 1;
    return true;
  }
  if (seq_greater(seq, remote_latest_)) {
    const uint16_t shift = static_cast<uint16_t>(seq - remote_latest_);
    remote_bits_ = shift >= 32 ? 0u : (remote_bits_ << shift);
    remote_bits_ |= 1u;
    remote_latest_ = seq;
    return true;
  }
  const uint16_t diff = static_cast<uint16_t>(remote_latest_ - seq);
  if (diff >= 32) return false;  // too old to track
  if (remote_bits_ & (1u << diff)) return false;  // duplicate
  remote_bits_ |= (1u << diff);
  return true;
}

void Connection::process_acks(uint16_t ack, uint32_t bits, Clock::time_point now) {
  for (uint16_t n = 0; n < 32; ++n) {
    if (!(bits & (1u << n))) continue;
    const uint16_t s = static_cast<uint16_t>(ack - n);
    const size_t slot = s % kWindow;
    if (!sent_valid_[slot] || sent_seq_[slot] != s || acked_[slot]) continue;
    acked_[slot] = true;
    ++packets_acked_;
    if (n == 0) {
      const double sample =
          std::chrono::duration<double, std::milli>(now - sent_time_[slot]).count();
      if (!has_rtt_) {
        srtt_ms_ = sample;
        has_rtt_ = true;
      } else {
        srtt_ms_ = 0.875 * srtt_ms_ + 0.125 * sample;
      }
    }
  }
}

Connection::Clock::duration Connection::resend_interval() const {
  const double ms = std::min(500.0, std::max(60.0, srtt_ms_ * 1.5));
  return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(ms));
}

bool Connection::on_packet(ByteReader& r, Clock::time_point now, std::vector<Incoming>& delivered) {
  const uint16_t seq = r.u16();
  const uint16_t ack = r.u16();
  const uint32_t ack_bits = r.u32();
  const uint16_t rel_ack = r.u16();
  const uint8_t rel_count = r.u8();
  if (!r.ok()) return false;

  // Parse reliable messages fully before mutating state, so a truncated
  // packet cannot half-apply.
  struct Parsed {
    uint16_t id;
    uint8_t type;
    std::vector<uint8_t> data;
  };
  std::vector<Parsed> msgs;
  msgs.reserve(rel_count);
  for (uint8_t i = 0; i < rel_count; ++i) {
    Parsed p;
    p.id = r.u16();
    p.type = r.u8();
    const uint8_t len = r.u8();
    p.data = r.bytes(len);
    if (!r.ok()) return false;
    msgs.push_back(std::move(p));
  }

  if (!register_remote(seq)) {
    ++duplicates_;
    return false;
  }
  ++packets_received_;
  last_recv_ = now;

  process_acks(ack, ack_bits, now);
  while (!unacked_.empty() && seq_less(unacked_.front().id, rel_ack)) unacked_.pop_front();

  for (auto& m : msgs) {
    if (m.id == expected_rel_) {
      ++expected_rel_;
      delivered.push_back(Incoming{m.type, std::move(m.data)});
    }  // else: duplicate (already delivered) or a gap; the sender will resend.
  }
  return true;
}

void Connection::write_header(ByteWriter& w, Clock::time_point now) {
  write_outer(w, PacketType::Data);
  w.u32(session_);

  const uint16_t seq = local_seq_++;
  // Count a loss when a packet falls out of the 32-packet ack window unacked.
  const uint16_t old = static_cast<uint16_t>(seq - 32);
  const size_t old_slot = old % kWindow;
  if (sent_valid_[old_slot] && sent_seq_[old_slot] == old && !acked_[old_slot]) ++packets_lost_;
  const size_t slot = seq % kWindow;
  sent_seq_[slot] = seq;
  sent_valid_[slot] = true;
  acked_[slot] = false;
  sent_time_[slot] = now;
  ++packets_sent_;

  w.u16(seq);
  w.u16(has_remote_ ? remote_latest_ : 0);
  w.u32(has_remote_ ? remote_bits_ : 0);
  w.u16(expected_rel_);

  // Select due reliable messages within the byte budget.
  std::vector<RelMsg*> chosen;
  size_t used = 0;
  const auto interval = resend_interval();
  for (auto& m : unacked_) {
    if (m.sent && now - m.last_sent < interval) continue;
    const size_t sz = 4 + m.data.size();
    if (used + sz > kReliableBudget) break;
    used += sz;
    chosen.push_back(&m);
    if (chosen.size() == 255) break;
  }
  w.u8(static_cast<uint8_t>(chosen.size()));
  for (RelMsg* m : chosen) {
    w.u16(m->id);
    w.u8(m->type);
    w.u8(static_cast<uint8_t>(m->data.size()));
    w.bytes(m->data.data(), m->data.size());
    m->sent = true;
    m->last_sent = now;
  }
  last_send_ = now;
}

bool Connection::queue_reliable(uint8_t type, std::vector<uint8_t> data) {
  if (unacked_.size() >= kReliableWindow || data.size() > 200) return false;
  RelMsg m;
  m.id = next_rel_id_++;
  m.type = type;
  m.data = std::move(data);
  unacked_.push_back(std::move(m));
  return true;
}

bool Connection::reliable_due(Clock::time_point now) const {
  const auto interval = resend_interval();
  for (const auto& m : unacked_) {
    if (!m.sent || now - m.last_sent >= interval) return true;
  }
  return false;
}

bool Connection::timed_out(Clock::time_point now, int timeout_ms) const {
  return now - last_recv_ > std::chrono::milliseconds(timeout_ms);
}

bool Connection::keepalive_due(Clock::time_point now, int interval_ms) const {
  return now - last_send_ >= std::chrono::milliseconds(interval_ms);
}

}  // namespace sa
