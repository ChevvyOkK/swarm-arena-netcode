#include <random>

#include "../src/common/bytes.hpp"
#include "../src/common/protocol.hpp"
#include "../src/net/conditioner.hpp"
#include "../src/net/connection.hpp"
#include "../src/net/transport.hpp"
#include "../src/server/server.hpp"
#include "minitest.hpp"

using namespace sa;
using Clock = std::chrono::steady_clock;
using ms = std::chrono::milliseconds;

TEST(bytes_roundtrip_and_underflow) {
  std::vector<uint8_t> buf;
  ByteWriter w(buf);
  w.u8(0xAB);
  w.u16(0xBEEF);
  w.u32(0xDEADBEEFu);
  w.u64(0x0123456789ABCDEFULL);
  w.str8("hello");
  ByteReader r(buf.data(), buf.size());
  CHECK(r.u8() == 0xAB);
  CHECK(r.u16() == 0xBEEF);
  CHECK(r.u32() == 0xDEADBEEFu);
  CHECK(r.u64() == 0x0123456789ABCDEFULL);
  CHECK(r.str8() == "hello");
  CHECK(r.ok());
  CHECK(r.remaining() == 0);
  r.u8();  // one byte too many
  CHECK(!r.ok());
  CHECK(r.u32() == 0);  // stays failed, returns zeros
  // Wire format is little-endian regardless of host.
  CHECK(buf[1] == 0xEF && buf[2] == 0xBE);
}

TEST(seq_wraparound_comparison) {
  CHECK(seq_greater(1, 0));
  CHECK(!seq_greater(0, 1));
  CHECK(seq_greater(0, 65535));  // wrapped
  CHECK(seq_less(65535, 0));
  CHECK(seq_greater(100, 65500));
  CHECK(!seq_greater(5, 5));
}

TEST(siphash_reference_vector_and_tokens) {
  // Reference vector from the SipHash paper: key 00..0f, empty input.
  const uint64_t k0 = 0x0706050403020100ULL, k1 = 0x0f0e0d0c0b0a0908ULL;
  CHECK(siphash24(k0, k1, nullptr, 0) == 0x726fdb47dd0e0e31ULL);
  uint8_t in15[15];
  for (int i = 0; i < 15; ++i) in15[i] = static_cast<uint8_t>(i);
  CHECK(siphash24(k0, k1, in15, 15) == 0xa129ca6149be45e5ULL);

  SecretKey key{1, 2};
  const uint64_t t = make_challenge_token(key, 0x7F000001u, 4000, 99, 7);
  CHECK(t == make_challenge_token(key, 0x7F000001u, 4000, 99, 7));
  CHECK(t != make_challenge_token(key, 0x7F000001u, 4001, 99, 7));  // bound to port
  CHECK(t != make_challenge_token(key, 0x7F000001u, 4000, 100, 7));  // bound to nonce
  CHECK(t != make_challenge_token(key, 0x7F000001u, 4000, 99, 8));  // bound to time bucket
  CHECK(t != make_challenge_token(SecretKey{1, 3}, 0x7F000001u, 4000, 99, 7));
}

TEST(conditioner_passthrough_loss_latency_jitter) {
  const auto t0 = Clock::now();
  {  // disabled config: nothing dropped, due immediately
    Conditioner<int> c(ConditionerConfig{});
    for (int i = 0; i < 100; ++i) c.submit(i, t0);
    int v, got = 0;
    while (c.pop_due(t0, v)) ++got;
    CHECK(got == 100);
  }
  {  // loss rate converges to configured value (seeded, deterministic)
    ConditionerConfig cfg;
    cfg.loss = 0.2;
    Conditioner<int> c(cfg);
    int delivered = 0;
    for (int i = 0; i < 50000; ++i) delivered += c.submit(i, t0) ? 1 : 0;
    CHECK_NEAR(1.0 - delivered / 50000.0, 0.2, 0.01);
    CHECK(c.dropped() + static_cast<uint64_t>(delivered) == 50000);
  }
  {  // latency: not due early, due after the delay
    ConditionerConfig cfg;
    cfg.latency_ms = 80;
    Conditioner<int> c(cfg);
    c.submit(1, t0);
    int v = 0;
    CHECK(!c.pop_due(t0 + ms(79), v));
    CHECK(c.pop_due(t0 + ms(80), v));
    CHECK(v == 1);
  }
  {  // jitter within [latency, latency+jitter], and it reorders packets
    ConditionerConfig cfg;
    cfg.latency_ms = 50;
    cfg.jitter_ms = 40;
    Conditioner<int> c(cfg);
    for (int i = 0; i < 200; ++i) c.submit(i, t0);
    int v;
    CHECK(!c.pop_due(t0 + ms(49), v));
    std::vector<int> order;
    while (c.pop_due(t0 + ms(91), v)) order.push_back(v);
    CHECK(order.size() == 200);
    bool reordered = false;
    for (size_t i = 1; i < order.size(); ++i) reordered |= order[i] < order[i - 1];
    CHECK(reordered);
  }
}

TEST(transport_conditioner_over_real_sockets) {
  Transport b;
  CHECK(b.open(0));
  ConditionerConfig cfg;
  cfg.latency_ms = 60;
  Transport a(cfg);
  CHECK(a.open(0));
  const std::vector<uint8_t> msg{1, 2, 3};
  const auto t0 = Clock::now();
  a.send_to(Endpoint::loopback(b.local_port()), msg);
  // Nothing arrives before the simulated latency has elapsed.
  std::this_thread::sleep_for(ms(20));
  a.flush();
  std::vector<uint8_t> buf;
  Endpoint from;
  CHECK(!b.recv_from(buf, from));
  const bool got = minitest::wait_until(
      [&] {
        a.flush();
        return b.recv_from(buf, from);
      },
      1000);
  const double elapsed = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  CHECK(got);
  CHECK(elapsed >= 59.0);
  CHECK(buf == msg);

  ConditionerConfig all_loss;
  all_loss.loss = 1.0;
  Transport c(all_loss);
  CHECK(c.open(0));
  c.send_to(Endpoint::loopback(b.local_port()), msg);
  std::this_thread::sleep_for(ms(30));
  CHECK(!b.recv_from(buf, from));
  CHECK(c.dropped_by_conditioner() == 1);
}

namespace {
// Builds a packet from `from` and feeds it to `to` unless `drop`.
bool exchange(Connection& from, Connection& to, Clock::time_point now, bool drop,
              std::vector<Connection::Incoming>& delivered) {
  std::vector<uint8_t> p;
  ByteWriter w(p);
  from.write_header(w, now);
  w.u8(0);
  if (drop) return false;
  ByteReader r(p.data(), p.size());
  PacketType t;
  if (!read_outer(r, t) || t != PacketType::Data) return false;
  r.u32();  // session
  return to.on_packet(r, now, delivered);
}
}  // namespace

TEST(connection_reliable_in_order_exactly_once_under_loss) {
  const Endpoint ep = Endpoint::loopback(1);
  auto now = Clock::now();
  Connection a(1, ep, now), b(1, ep, now);
  for (uint8_t i = 0; i < 100; ++i) CHECK(a.queue_reliable(1, {i}));
  std::mt19937 rng(7);
  std::bernoulli_distribution lose(0.30);
  std::vector<Connection::Incoming> at_b, at_a;
  for (int step = 0; step < 400; ++step) {
    now += ms(10);
    exchange(a, b, now, lose(rng), at_b);
    exchange(b, a, now, lose(rng), at_a);
  }
  CHECK(at_b.size() == 100);
  bool ordered = at_b.size() == 100;
  for (size_t i = 0; ordered && i < at_b.size(); ++i) ordered = at_b[i].data[0] == i;
  CHECK(ordered);
  CHECK(a.reliable_in_flight() == 0);
  CHECK(a.packets_lost() > 0);  // loss was actually observed through the ack window
}

TEST(connection_rejects_duplicate_and_old_packets) {
  const Endpoint ep = Endpoint::loopback(1);
  auto now = Clock::now();
  Connection a(1, ep, now), b(1, ep, now);
  std::vector<uint8_t> p;
  ByteWriter w(p);
  a.write_header(w, now);
  w.u8(0);
  std::vector<Connection::Incoming> d;
  auto feed = [&]() {
    ByteReader r(p.data(), p.size());
    PacketType t;
    read_outer(r, t);
    r.u32();
    return b.on_packet(r, now, d);
  };
  CHECK(feed());
  CHECK(!feed());  // replay
  CHECK(b.duplicates_dropped() == 1);
  // Truncated packet is rejected without touching state.
  p.resize(p.size() - 5);
  ByteReader r(p.data(), p.size());
  PacketType t;
  read_outer(r, t);
  r.u32();
  CHECK(!b.on_packet(r, now, d));
}

TEST(connection_rtt_estimate) {
  const Endpoint ep = Endpoint::loopback(1);
  auto now = Clock::now();
  Connection a(1, ep, now), b(1, ep, now);
  std::vector<Connection::Incoming> d;
  auto make = [&](Connection& c) {
    std::vector<uint8_t> p;
    ByteWriter w(p);
    c.write_header(w, now);
    w.u8(0);
    return p;
  };
  auto deliver = [&](Connection& c, const std::vector<uint8_t>& p) {
    ByteReader r(p.data(), p.size());
    PacketType t;
    read_outer(r, t);
    r.u32();
    return c.on_packet(r, now, d);
  };
  for (int i = 0; i < 20; ++i) {
    auto pa = make(a);   // A sends at t
    now += ms(25);       // one-way 25 ms
    deliver(b, pa);
    auto pb = make(b);   // B replies (acks A's packet) at t+25
    now += ms(25);
    deliver(a, pb);      // A receives at t+50
  }
  CHECK_NEAR(a.rtt_ms(), 50.0, 1.0);
}

namespace {
// Raw-socket test peer used to drive the server handshake byte by byte.
struct RawClient {
  UdpSocket sock;
  Endpoint server;
  explicit RawClient(uint16_t port) : server(Endpoint::loopback(port)) { sock.bind(0); }
  void send(const std::vector<uint8_t>& p) { sock.send_to(server, p.data(), p.size()); }
  bool recv(std::vector<uint8_t>& out, int timeout_ms) {
    uint8_t buf[2048];
    Endpoint from;
    const bool ok = minitest::wait_until(
        [&] {
          const int n = sock.recv_from(buf, sizeof(buf), from);
          if (n < 0) return false;
          out.assign(buf, buf + n);
          return true;
        },
        timeout_ms);
    return ok;
  }
};
}  // namespace

TEST(integ_handshake_challenge_response) {
  Server::Config cfg;
  cfg.timeout_ms = 400;
  Server server(cfg);
  CHECK(server.start());
  RawClient c(server.port());
  std::vector<uint8_t> reply;

  // 1. Unpadded request is ignored (anti-amplification).
  auto small = make_connect_request(42);
  small.resize(100);
  c.send(small);
  CHECK(!c.recv(reply, 150));

  // 2. Padded request -> Challenge which is smaller than the request.
  c.send(make_connect_request(42));
  CHECK(c.recv(reply, 1000));
  CHECK(reply.size() < kConnectRequestSize);
  ByteReader r(reply.data(), reply.size());
  PacketType t;
  CHECK(read_outer(r, t) && t == PacketType::Challenge);
  const uint64_t nonce = r.u64();
  const uint64_t token = r.u64();
  CHECK(nonce == 42);

  // 3. Wrong token is denied and creates no connection.
  c.send(make_connect_response(42, token ^ 1));
  CHECK(c.recv(reply, 1000));
  ByteReader rd(reply.data(), reply.size());
  CHECK(read_outer(rd, t) && t == PacketType::ConnectDenied);
  CHECK(server.connection_count() == 0);

  // 4. Correct token is accepted; retransmitted response gets the same session.
  c.send(make_connect_response(42, token));
  CHECK(c.recv(reply, 1000));
  ByteReader ra(reply.data(), reply.size());
  CHECK(read_outer(ra, t) && t == PacketType::ConnectAccept);
  CHECK(ra.u64() == 42);
  const uint32_t session = ra.u32();
  CHECK(session != 0);
  CHECK(server.connection_count() == 1);
  c.send(make_connect_response(42, token));
  CHECK(c.recv(reply, 1000));
  ByteReader rb(reply.data(), reply.size());
  CHECK(read_outer(rb, t) && t == PacketType::ConnectAccept);
  rb.u64();
  CHECK(rb.u32() == session);
  CHECK(server.connection_count() == 1);

  // 5. Token is bound to the client's address: another socket cannot reuse it.
  RawClient other(server.port());
  other.send(make_connect_response(42, token));
  CHECK(other.recv(reply, 1000));
  ByteReader rc(reply.data(), reply.size());
  CHECK(read_outer(rc, t) && t == PacketType::ConnectDenied);

  // 6. Explicit disconnect removes the connection.
  c.send(make_disconnect(session));
  CHECK(minitest::wait_until([&] { return server.connection_count() == 0; }, 1000));
  server.stop();
}

TEST(integ_connection_timeout_and_keepalive) {
  Server::Config cfg;
  cfg.timeout_ms = 500;
  Server server(cfg);
  CHECK(server.start());
  RawClient c(server.port());
  std::vector<uint8_t> reply;
  c.send(make_connect_request(7));
  CHECK(c.recv(reply, 1000));
  ByteReader r(reply.data(), reply.size());
  PacketType t;
  read_outer(r, t);
  r.u64();
  const uint64_t token = r.u64();
  c.send(make_connect_response(7, token));
  CHECK(c.recv(reply, 1000));
  ByteReader ra(reply.data(), reply.size());
  read_outer(ra, t);
  ra.u64();
  const uint32_t session = ra.u32();

  // Server sends keepalive Data packets on an idle connection; the client-side
  // Connection object parses them.
  Connection conn(session, c.server, Clock::now());
  CHECK(c.recv(reply, 1000));
  ByteReader rk(reply.data(), reply.size());
  CHECK(read_outer(rk, t) && t == PacketType::Data);
  CHECK(rk.u32() == session);
  std::vector<Connection::Incoming> d;
  CHECK(conn.on_packet(rk, Clock::now(), d));
  CHECK(rk.u8() == static_cast<uint8_t>(PayloadKind::None));

  // Silent client is timed out.
  CHECK(minitest::wait_until([&] { return server.connection_count() == 0; }, 3000));
  server.stop();
}
