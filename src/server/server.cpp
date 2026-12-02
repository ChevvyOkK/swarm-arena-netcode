#include "server.hpp"

#include <random>

namespace sa {

namespace {
constexpr int kBucketSeconds = 5;
constexpr int kKeepaliveMs = 250;
}  // namespace

Server::Server(const Config& cfg) : cfg_(cfg), transport_(cfg.conditioner) {
  std::random_device rd;
  secret_.k0 = (static_cast<uint64_t>(rd()) << 32) | rd();
  secret_.k1 = (static_cast<uint64_t>(rd()) << 32) | rd();
}

Server::~Server() { stop(); }

bool Server::start() {
  if (running_.load()) return true;
  if (!transport_.open(cfg_.port)) return false;
  epoch_ = Clock::now();
  running_.store(true);
  io_thread_ = std::thread([this] { io_loop(); });
  return true;
}

void Server::stop() {
  if (!running_.exchange(false)) return;
  if (io_thread_.joinable()) io_thread_.join();
}

uint64_t Server::bucket(Clock::time_point now) const {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(now - epoch_).count() / kBucketSeconds);
}

uint64_t Server::token_for(const Endpoint& ep, uint64_t nonce, uint64_t b) const {
  return make_challenge_token(secret_, ep.ip, ep.port, nonce, b);
}

void Server::io_loop() {
  std::vector<uint8_t> buf;
  Endpoint from;
  auto next_service = Clock::now();
  while (running_.load()) {
    transport_.wait_readable(1);
    const auto now = Clock::now();
    while (transport_.recv_from(buf, from)) handle_datagram(buf, from, now);
    transport_.flush();
    if (now >= next_service) {
      service(now);
      next_service = now + std::chrono::milliseconds(5);
    }
  }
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
        drop_connection(it->second);  // same address reconnecting with a new nonce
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
        session = rng();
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
      std::vector<Connection::Incoming> delivered;
      if (!it->second.conn.on_packet(r, now, delivered)) return;
      // M1: the connection layer is live; game messages are handled from M2.
      break;
    }
    case PacketType::Disconnect: {
      const uint32_t session = r.u32();
      if (!r.ok()) return;
      auto it = peers_.find(session);
      if (it != peers_.end() && it->second.conn.remote() == from) drop_connection(session);
      break;
    }
    default:
      break;  // Challenge/Accept/Denied are client-bound; ignore.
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
  for (uint32_t s : dead) drop_connection(s);
}

void Server::drop_connection(uint32_t session) {
  auto it = peers_.find(session);
  if (it == peers_.end()) return;
  by_addr_.erase(it->second.conn.remote());
  peers_.erase(it);
  conn_count_.store(peers_.size());
}

}  // namespace sa
