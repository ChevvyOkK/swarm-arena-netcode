#include "protocol.hpp"

namespace sa {

namespace {
inline uint64_t rotl(uint64_t x, int b) { return (x << b) | (x >> (64 - b)); }
}  // namespace

// SipHash-2-4 (public domain reference algorithm).
uint64_t siphash24(uint64_t k0, uint64_t k1, const uint8_t* in, size_t len) {
  uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
  uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
  uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
  uint64_t v3 = 0x7465646279746573ULL ^ k1;
  auto round = [&]() {
    v0 += v1;
    v1 = rotl(v1, 13);
    v1 ^= v0;
    v0 = rotl(v0, 32);
    v2 += v3;
    v3 = rotl(v3, 16);
    v3 ^= v2;
    v0 += v3;
    v3 = rotl(v3, 21);
    v3 ^= v0;
    v2 += v1;
    v1 = rotl(v1, 17);
    v1 ^= v2;
    v2 = rotl(v2, 32);
  };
  size_t i = 0;
  for (; i + 8 <= len; i += 8) {
    uint64_t m = 0;
    for (int j = 0; j < 8; ++j) m |= static_cast<uint64_t>(in[i + j]) << (8 * j);
    v3 ^= m;
    round();
    round();
    v0 ^= m;
  }
  uint64_t b = static_cast<uint64_t>(len) << 56;
  for (size_t j = 0; i + j < len; ++j) b |= static_cast<uint64_t>(in[i + j]) << (8 * j);
  v3 ^= b;
  round();
  round();
  v0 ^= b;
  v2 ^= 0xff;
  round();
  round();
  round();
  round();
  return v0 ^ v1 ^ v2 ^ v3;
}

uint64_t make_challenge_token(const SecretKey& key, uint32_t ip, uint16_t port, uint64_t nonce,
                              uint64_t bucket) {
  std::vector<uint8_t> buf;
  ByteWriter w(buf);
  w.u32(ip);
  w.u16(port);
  w.u64(nonce);
  w.u64(bucket);
  return siphash24(key.k0, key.k1, buf.data(), buf.size());
}

void write_outer(ByteWriter& w, PacketType type) {
  w.u16(kMagic);
  w.u8(kVersion);
  w.u8(static_cast<uint8_t>(type));
}

bool read_outer(ByteReader& r, PacketType& type) {
  const uint16_t magic = r.u16();
  const uint8_t version = r.u8();
  const uint8_t t = r.u8();
  if (!r.ok() || magic != kMagic || version != kVersion) return false;
  if (t < 1 || t > 7) return false;
  type = static_cast<PacketType>(t);
  return true;
}

std::vector<uint8_t> make_connect_request(uint64_t nonce) {
  std::vector<uint8_t> p;
  ByteWriter w(p);
  write_outer(w, PacketType::ConnectRequest);
  w.u64(nonce);
  w.zeros(kConnectRequestSize - p.size());
  return p;
}

std::vector<uint8_t> make_challenge(uint64_t nonce, uint64_t token) {
  std::vector<uint8_t> p;
  ByteWriter w(p);
  write_outer(w, PacketType::Challenge);
  w.u64(nonce);
  w.u64(token);
  return p;
}

std::vector<uint8_t> make_connect_response(uint64_t nonce, uint64_t token) {
  std::vector<uint8_t> p;
  ByteWriter w(p);
  write_outer(w, PacketType::ConnectResponse);
  w.u64(nonce);
  w.u64(token);
  return p;
}

std::vector<uint8_t> make_connect_accept(uint64_t nonce, uint32_t session) {
  std::vector<uint8_t> p;
  ByteWriter w(p);
  write_outer(w, PacketType::ConnectAccept);
  w.u64(nonce);
  w.u32(session);
  return p;
}

std::vector<uint8_t> make_connect_denied(uint64_t nonce, DenyReason reason) {
  std::vector<uint8_t> p;
  ByteWriter w(p);
  write_outer(w, PacketType::ConnectDenied);
  w.u64(nonce);
  w.u8(static_cast<uint8_t>(reason));
  return p;
}

std::vector<uint8_t> make_disconnect(uint32_t session) {
  std::vector<uint8_t> p;
  ByteWriter w(p);
  write_outer(w, PacketType::Disconnect);
  w.u32(session);
  return p;
}

}  // namespace sa
