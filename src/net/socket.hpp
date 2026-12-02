#pragma once
// Thin non-blocking IPv4 UDP socket wrapper (POSIX + Winsock).
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace sa {

struct Endpoint {
  uint32_t ip = 0;    // host byte order
  uint16_t port = 0;  // host byte order
  bool operator==(const Endpoint& o) const { return ip == o.ip && port == o.port; }
  bool operator!=(const Endpoint& o) const { return !(*this == o); }
  static Endpoint loopback(uint16_t port) { return Endpoint{0x7F000001u, port}; }
  std::string str() const;
};

struct EndpointHash {
  size_t operator()(const Endpoint& e) const {
    return std::hash<uint64_t>()((static_cast<uint64_t>(e.ip) << 16) | e.port);
  }
};

class UdpSocket {
 public:
  UdpSocket();
  ~UdpSocket();
  UdpSocket(const UdpSocket&) = delete;
  UdpSocket& operator=(const UdpSocket&) = delete;

  // Binds to 0.0.0.0:port (0 = ephemeral). Returns false on failure.
  bool bind(uint16_t port);
  uint16_t local_port() const { return local_port_; }
  bool is_open() const { return fd_ != kInvalid; }

  // Returns number of bytes received (>= 0) or -1 if nothing is available.
  int recv_from(uint8_t* buf, size_t cap, Endpoint& from);
  bool send_to(const Endpoint& to, const uint8_t* data, size_t len);
  // Waits until readable or timeout. Returns true if readable.
  bool wait_readable(int timeout_ms);
  void close();

 private:
#ifdef _WIN32
  using Handle = unsigned long long;  // SOCKET
  static constexpr Handle kInvalid = ~0ULL;
#else
  using Handle = int;
  static constexpr Handle kInvalid = -1;
#endif
  Handle fd_ = kInvalid;
  uint16_t local_port_ = 0;
};

}  // namespace sa
