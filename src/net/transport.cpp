#include "transport.hpp"

#include <algorithm>

namespace sa {

namespace {
ConditionerConfig with_seed(ConditionerConfig c, uint64_t salt) {
  c.seed ^= salt;
  return c;
}
constexpr size_t kRecvBuffer = 2048;
}  // namespace

Transport::Transport(const ConditionerConfig& cfg)
    : conditioned_(cfg.enabled()),
      in_(with_seed(cfg, 0x1111)),
      out_(with_seed(cfg, 0x2222)) {}

Transport::~Transport() {
  if (mem_) mem_->unbind(mem_ep_);
}

bool Transport::open_mem(MemNet& net, uint16_t port) {
  if (!net.bind(port, mem_ep_)) return false;
  mem_ = &net;
  return true;
}

void Transport::set_conditioner(const ConditionerConfig& cfg) {
  in_.set_config(with_seed(cfg, 0x1111));
  out_.set_config(with_seed(cfg, 0x2222));
  conditioned_ = true;
}

// Sends one datagram on the underlying medium (UDP socket or in-memory network).
void Transport::emit(const Endpoint& to, const std::vector<uint8_t>& data) {
  if (mem_) {
    mem_->send(mem_ep_, to, data);
  } else {
    sock_.send_to(to, data.data(), data.size());
  }
}

int Transport::raw_recv(uint8_t* buf, size_t cap, Endpoint& from) {
  if (!mem_) return sock_.recv_from(buf, cap, from);
  std::vector<uint8_t> d;
  if (!mem_->recv(mem_ep_, d, from)) return -1;
  if (d.size() > cap) d.resize(cap);
  std::copy(d.begin(), d.end(), buf);
  return static_cast<int>(d.size());
}

void Transport::raw_send(const Datagram& d) {
  emit(d.peer, d.data);
  bytes_sent_.fetch_add(d.data.size(), std::memory_order_relaxed);
  packets_sent_.fetch_add(1, std::memory_order_relaxed);
}

void Transport::send_to(const Endpoint& to, const std::vector<uint8_t>& data) {
  if (!conditioned_) {
    emit(to, data);
    bytes_sent_.fetch_add(data.size(), std::memory_order_relaxed);
    packets_sent_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  out_.submit(Datagram{to, data}, Clock::now());
  flush();
}

void Transport::flush() {
  if (!conditioned_) return;
  const auto now = Clock::now();
  Datagram d;
  while (out_.pop_due(now, d)) raw_send(d);
}

bool Transport::recv_from(std::vector<uint8_t>& buf, Endpoint& from) {
  if (!conditioned_) {
    uint8_t raw[kRecvBuffer];
    const int n = raw_recv(raw, sizeof(raw), from);
    if (n < 0) return false;
    buf.assign(raw, raw + n);
    bytes_recv_.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
    packets_recv_.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  const auto now = Clock::now();
  uint8_t tmp[kRecvBuffer];
  Endpoint ep;
  int n;
  while ((n = raw_recv(tmp, sizeof(tmp), ep)) >= 0) {
    in_.submit(Datagram{ep, std::vector<uint8_t>(tmp, tmp + n)}, now);
  }
  Datagram d;
  if (in_.pop_due(now, d)) {
    buf = std::move(d.data);
    from = d.peer;
    bytes_recv_.fetch_add(buf.size(), std::memory_order_relaxed);
    packets_recv_.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  return false;
}

bool Transport::wait_readable(int timeout_ms) {
  if (mem_) return true;  // single-threaded host: never blocks
  if (conditioned_ && (in_.pending() > 0 || out_.pending() > 0)) {
    return sock_.wait_readable(timeout_ms > 1 ? 1 : timeout_ms);
  }
  return sock_.wait_readable(timeout_ms);
}

}  // namespace sa
