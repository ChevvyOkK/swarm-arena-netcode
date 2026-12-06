#pragma once
// In-memory datagram network: a drop-in alternative to real UDP sockets for
// single-threaded hosts (the WebAssembly demo). Transport talks to it exactly
// as it talks to UdpSocket, so the conditioner, handshake, Connection layer
// and snapshot code run unchanged. Not thread-safe by design.
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <utility>
#include <vector>

#include "socket.hpp"

namespace sa {

class MemNet {
 public:
  // port 0 = pick a free ephemeral port. Returns false if the port is taken.
  bool bind(uint16_t port, Endpoint& out) {
    if (port == 0) {
      do {
        port = next_port_++;
        if (next_port_ < 40000) next_port_ = 40000;
      } while (boxes_.count(port) != 0);
    } else if (boxes_.count(port) != 0) {
      return false;
    }
    boxes_[port];
    out = Endpoint::loopback(port);
    return true;
  }
  void unbind(const Endpoint& ep) { boxes_.erase(ep.port); }

  // Datagrams to an unbound endpoint vanish, like UDP to a closed port.
  void send(const Endpoint& from, const Endpoint& to, const std::vector<uint8_t>& data) {
    auto it = boxes_.find(to.port);
    if (it != boxes_.end()) it->second.emplace_back(from, data);
  }
  bool recv(const Endpoint& at, std::vector<uint8_t>& data, Endpoint& from) {
    auto it = boxes_.find(at.port);
    if (it == boxes_.end() || it->second.empty()) return false;
    from = it->second.front().first;
    data = std::move(it->second.front().second);
    it->second.pop_front();
    return true;
  }

 private:
  uint16_t next_port_ = 40000;
  std::unordered_map<uint16_t, std::deque<std::pair<Endpoint, std::vector<uint8_t>>>> boxes_;
};

}  // namespace sa
