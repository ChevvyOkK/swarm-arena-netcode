#pragma once
// Transport = UdpSocket + optional network conditioner on both directions.
// Latency/jitter/loss are applied per direction: with latency_ms = 40 the
// round trip is ~80 ms, and loss = 0.05 drops 5% of packets each way.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <vector>

#include "conditioner.hpp"
#include "memnet.hpp"
#include "socket.hpp"

namespace sa {

struct Datagram {
  Endpoint peer;
  std::vector<uint8_t> data;
};

class Transport {
 public:
  using Clock = std::chrono::steady_clock;

  explicit Transport(const ConditionerConfig& cfg = ConditionerConfig());
  ~Transport();
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;

  bool open(uint16_t port) { return sock_.bind(port); }
  // Attach to an in-memory network instead of a UDP socket (single-threaded use).
  bool open_mem(MemNet& net, uint16_t port);
  uint16_t local_port() const { return mem_ ? mem_ep_.port : sock_.local_port(); }
  // Changes loss/latency/jitter at runtime; the conditioner stays active.
  void set_conditioner(const ConditionerConfig& cfg);

  void send_to(const Endpoint& to, const std::vector<uint8_t>& data);
  // Delivers one datagram if available (and, with a conditioner, due).
  bool recv_from(std::vector<uint8_t>& buf, Endpoint& from);
  // Sends delayed outgoing datagrams whose time has come.
  void flush();
  // Blocks up to timeout_ms for incoming data (returns early if delayed
  // datagrams are pending, so the caller polls them quickly).
  bool wait_readable(int timeout_ms);

  uint64_t bytes_sent() const { return bytes_sent_.load(std::memory_order_relaxed); }
  uint64_t bytes_received() const { return bytes_recv_.load(std::memory_order_relaxed); }
  uint64_t packets_sent() const { return packets_sent_.load(std::memory_order_relaxed); }
  uint64_t packets_received() const { return packets_recv_.load(std::memory_order_relaxed); }
  uint64_t dropped_by_conditioner() const { return in_.dropped() + out_.dropped(); }
  uint64_t submitted_to_conditioner() const { return in_.submitted() + out_.submitted(); }

 private:
  void raw_send(const Datagram& d);
  void emit(const Endpoint& to, const std::vector<uint8_t>& data);
  int raw_recv(uint8_t* buf, size_t cap, Endpoint& from);

  UdpSocket sock_;
  MemNet* mem_ = nullptr;
  Endpoint mem_ep_;
  bool conditioned_;
  Conditioner<Datagram> in_;
  Conditioner<Datagram> out_;
  std::atomic<uint64_t> bytes_sent_{0};
  std::atomic<uint64_t> bytes_recv_{0};
  std::atomic<uint64_t> packets_sent_{0};
  std::atomic<uint64_t> packets_recv_{0};
};

}  // namespace sa
