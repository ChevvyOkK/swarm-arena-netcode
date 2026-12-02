#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../common/protocol.hpp"
#include "../net/connection.hpp"
#include "../net/transport.hpp"

namespace sa {

class Server {
 public:
  using Clock = std::chrono::steady_clock;

  struct Config {
    uint16_t port = 0;  // 0 = ephemeral (tests)
    ConditionerConfig conditioner;
    int timeout_ms = 3000;
    size_t max_clients = 1024;
  };

  explicit Server(const Config& cfg);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  bool start();
  void stop();
  uint16_t port() const { return transport_.local_port(); }

  size_t connection_count() const { return conn_count_.load(); }
  uint64_t bytes_sent() const { return transport_.bytes_sent(); }
  uint64_t bytes_received() const { return transport_.bytes_received(); }

 private:
  struct Peer {
    Connection conn;
    uint64_t nonce;
  };

  void io_loop();
  void handle_datagram(const std::vector<uint8_t>& buf, const Endpoint& from, Clock::time_point now);
  void service(Clock::time_point now);
  void drop_connection(uint32_t session);
  uint64_t bucket(Clock::time_point now) const;
  uint64_t token_for(const Endpoint& ep, uint64_t nonce, uint64_t bucket) const;

  Config cfg_;
  Transport transport_;
  SecretKey secret_;
  Clock::time_point epoch_;
  std::unordered_map<uint32_t, Peer> peers_;
  std::unordered_map<Endpoint, uint32_t, EndpointHash> by_addr_;
  std::atomic<size_t> conn_count_{0};
  std::atomic<bool> running_{false};
  std::thread io_thread_;
};

}  // namespace sa
