#pragma once
// Per-peer connection state shared by client and server: packet sequence
// numbers + ack bitfield (RTT, loss and duplicate detection) and the reliable
// ordered message channel layered on top of unreliable datagrams.
//
// Data packet layout (after the 4-byte outer header):
//   u32 session | u16 seq | u16 ack | u32 ack_bits | u16 rel_ack |
//   u8 rel_count | rel_count x { u16 id, u8 type, u8 len, bytes } | payload
#include <chrono>
#include <cstdint>
#include <deque>
#include <vector>

#include "../common/bytes.hpp"
#include "../common/protocol.hpp"
#include "socket.hpp"

namespace sa {

class Connection {
 public:
  using Clock = std::chrono::steady_clock;

  struct Incoming {
    uint8_t type;
    std::vector<uint8_t> data;
  };

  Connection(uint32_t session, const Endpoint& remote, Clock::time_point now);

  uint32_t session() const { return session_; }
  const Endpoint& remote() const { return remote_; }

  // Parses everything after the session id. On success the reader is left at
  // the unreliable payload and newly delivered reliable messages (in order,
  // each exactly once) are appended to `delivered`. Returns false for
  // malformed or duplicate/too-old packets, which must then be dropped.
  bool on_packet(ByteReader& r, Clock::time_point now, std::vector<Incoming>& delivered);

  // Writes the outer header and the whole data-packet header (including due
  // reliable messages). The caller appends the unreliable payload.
  void write_header(ByteWriter& w, Clock::time_point now);

  // Queues a reliable message (payload <= 200 bytes). Returns false if the
  // window is full (peer is not acking; caller should drop the connection).
  bool queue_reliable(uint8_t type, std::vector<uint8_t> data);

  bool reliable_due(Clock::time_point now) const;
  bool timed_out(Clock::time_point now, int timeout_ms) const;
  bool keepalive_due(Clock::time_point now, int interval_ms) const;

  double rtt_ms() const { return srtt_ms_; }
  uint64_t packets_sent() const { return packets_sent_; }
  uint64_t packets_received() const { return packets_received_; }
  uint64_t packets_acked() const { return packets_acked_; }
  uint64_t packets_lost() const { return packets_lost_; }
  uint64_t duplicates_dropped() const { return duplicates_; }
  size_t reliable_in_flight() const { return unacked_.size(); }

 private:
  struct RelMsg {
    uint16_t id;
    uint8_t type;
    std::vector<uint8_t> data;
    bool sent = false;
    Clock::time_point last_sent;
  };

  bool register_remote(uint16_t seq);
  void process_acks(uint16_t ack, uint32_t bits, Clock::time_point now);
  Clock::duration resend_interval() const;

  uint32_t session_;
  Endpoint remote_;

  // Packet-level acks.
  uint16_t local_seq_ = 0;
  bool has_remote_ = false;
  uint16_t remote_latest_ = 0;
  uint32_t remote_bits_ = 0;
  static constexpr size_t kWindow = 256;
  uint16_t sent_seq_[kWindow] = {};
  bool sent_valid_[kWindow] = {};
  bool acked_[kWindow] = {};
  Clock::time_point sent_time_[kWindow];
  double srtt_ms_ = 0.0;
  bool has_rtt_ = false;
  uint64_t packets_sent_ = 0;
  uint64_t packets_received_ = 0;
  uint64_t packets_acked_ = 0;
  uint64_t packets_lost_ = 0;
  uint64_t duplicates_ = 0;

  // Reliable channel.
  uint16_t next_rel_id_ = 0;
  uint16_t expected_rel_ = 0;
  std::deque<RelMsg> unacked_;

  Clock::time_point last_recv_;
  Clock::time_point last_send_;
};

}  // namespace sa
