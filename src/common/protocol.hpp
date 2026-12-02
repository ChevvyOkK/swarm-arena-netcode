#pragma once
// Wire protocol definitions. See docs/protocol.md for the full specification.
#include <cstdint>
#include <vector>

#include "bytes.hpp"

namespace sa {

constexpr uint16_t kMagic = 0x534E;  // "SN"
constexpr uint8_t kVersion = 1;
constexpr size_t kMaxPacket = 1472;          // 1500 MTU - IP/UDP headers
constexpr size_t kConnectRequestSize = 512;  // padded: Challenge must be smaller (anti-amplification)
constexpr size_t kReliableBudget = 300;      // max bytes of reliable messages per packet
constexpr size_t kReliableWindow = 2048;     // max unacked reliable messages per connection

enum class PacketType : uint8_t {
  ConnectRequest = 1,
  Challenge = 2,
  ConnectResponse = 3,
  ConnectAccept = 4,
  ConnectDenied = 5,
  Data = 6,
  Disconnect = 7,
};

enum class DenyReason : uint8_t { BadToken = 1, ServerFull = 2 };

// Unreliable payload kind carried in a Data packet after the reliable section.
enum class PayloadKind : uint8_t { None = 0, Input = 1, Snapshot = 2 };

// Reliable message types (ordered, exactly-once delivery).
enum class RelType : uint8_t {
  JoinGame = 1,     // C->S: name, resume_key
  LeaveGame = 2,    // C->S
  Joined = 10,      // S->C: player id, resume_key
  Died = 11,        // S->C: eater id
  PlayerInfo = 12,  // S->C: id, name
  PlayerLeft = 13,  // S->C: id
};

struct SecretKey {
  uint64_t k0 = 0;
  uint64_t k1 = 0;
};

uint64_t siphash24(uint64_t k0, uint64_t k1, const uint8_t* data, size_t len);

// Stateless challenge token bound to (client address, client nonce, time bucket).
uint64_t make_challenge_token(const SecretKey& key, uint32_t ip, uint16_t port, uint64_t nonce,
                              uint64_t bucket);

// Packet builders for the connection handshake.
std::vector<uint8_t> make_connect_request(uint64_t nonce);
std::vector<uint8_t> make_challenge(uint64_t nonce, uint64_t token);
std::vector<uint8_t> make_connect_response(uint64_t nonce, uint64_t token);
std::vector<uint8_t> make_connect_accept(uint64_t nonce, uint32_t session);
std::vector<uint8_t> make_connect_denied(uint64_t nonce, DenyReason reason);
std::vector<uint8_t> make_disconnect(uint32_t session);

void write_outer(ByteWriter& w, PacketType type);
// Validates magic + version and reads the type.
bool read_outer(ByteReader& r, PacketType& type);

}  // namespace sa
