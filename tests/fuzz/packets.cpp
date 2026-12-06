#include <algorithm>
#include <cstdlib>

#include "baseline.hpp"
#include "net/connection.hpp"

namespace {

template <class Entity>
bool strictly_sorted(const std::vector<Entity>& entities) {
  return std::adjacent_find(entities.begin(), entities.end(),
                            [](const Entity& a, const Entity& b) { return a.id >= b.id; }) == entities.end();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* bytes, size_t size) {
  if (size > sa::kMaxPacket) return 0;
  sa::ByteReader reader(bytes, size);
  sa::PacketType kind{};
  if (!sa::read_outer(reader, kind) || kind != sa::PacketType::Data) return 0;

  const auto session = reader.u32();
  if (!reader.ok()) return 0;
  const auto* header = reader.cursor();
  const auto header_size = reader.remaining();
  sa::Connection receiver(session, sa::Endpoint::loopback(1), {});
  std::vector<sa::Connection::Incoming> messages;
  if (!receiver.on_packet(reader, {}, messages)) return 0;

  sa::ByteReader duplicate(header, header_size);
  std::vector<sa::Connection::Incoming> repeated;
  if (receiver.on_packet(duplicate, {}, repeated) || !repeated.empty()) std::abort();

  if (reader.u8() != static_cast<uint8_t>(sa::PayloadKind::Snapshot)) return 0;
  sa::SnapshotHeader snapshot{};
  if (!sa::decode_snapshot_header(reader, snapshot)) return 0;
  const auto base = demo_baseline();
  sa::VisibleSet decoded;
  if (sa::decode_snapshot_body(reader, snapshot.baseline_tick ? &base : nullptr, decoded) &&
      (!reader.ok() || !strictly_sorted(decoded.players) || !strictly_sorted(decoded.food))) {
    std::abort();
  }
  return 0;
}
