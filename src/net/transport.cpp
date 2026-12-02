#include "transport.hpp"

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

void Transport::raw_send(const Datagram& d) {
  if (sock_.send_to(d.peer, d.data.data(), d.data.size())) {
    bytes_sent_.fetch_add(d.data.size(), std::memory_order_relaxed);
    packets_sent_.fetch_add(1, std::memory_order_relaxed);
  }
}

void Transport::send_to(const Endpoint& to, const std::vector<uint8_t>& data) {
  if (!conditioned_) {
    sock_.send_to(to, data.data(), data.size());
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
    buf.resize(kRecvBuffer);
    const int n = sock_.recv_from(buf.data(), buf.size(), from);
    if (n < 0) return false;
    buf.resize(static_cast<size_t>(n));
    bytes_recv_.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
    packets_recv_.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  const auto now = Clock::now();
  uint8_t tmp[kRecvBuffer];
  Endpoint ep;
  int n;
  while ((n = sock_.recv_from(tmp, sizeof(tmp), ep)) >= 0) {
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
  if (conditioned_ && (in_.pending() > 0 || out_.pending() > 0)) {
    return sock_.wait_readable(timeout_ms > 1 ? 1 : timeout_ms);
  }
  return sock_.wait_readable(timeout_ms);
}

}  // namespace sa
