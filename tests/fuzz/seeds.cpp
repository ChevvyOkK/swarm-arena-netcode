#include <filesystem>
#include <fstream>
#include <iostream>
#include <utility>

#include "baseline.hpp"
#include "net/connection.hpp"

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: swarm_fuzz_seeds DIRECTORY\n";
    return 2;
  }
  const std::filesystem::path dir(argv[1]);
  std::filesystem::create_directories(dir);
  sa::Connection sender(1, sa::Endpoint::loopback(1), {});
  const auto base = demo_baseline();
  auto visible = base;
  visible.players.erase(visible.players.begin() + 1);
  visible.players.front().x += 10;
  visible.players.push_back({10, 160, 165, 25});
  visible.food.push_back({4, 170, 175});

  std::vector<uint8_t> joined;
  sa::ByteWriter joined_writer(joined);
  joined_writer.u16(7);
  joined_writer.u64(42);
  if (!sender.queue_reliable(static_cast<uint8_t>(sa::RelType::Joined), std::move(joined))) return 1;

  for (const bool delta : {false, true}) {
    std::vector<uint8_t> bytes;
    sa::ByteWriter writer(bytes);
    sender.write_header(writer, {});
    writer.u8(static_cast<uint8_t>(sa::PayloadKind::Snapshot));
    sa::encode_snapshot(writer, {2, delta ? 1u : 0u, 3}, visible, delta ? &base : nullptr);
    std::ofstream file(dir / (delta ? "delta-snapshot" : "full-snapshot"), std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file) return 1;
  }

  const auto handshake = sa::make_connect_request(1);
  std::ofstream file(dir / "connect-request", std::ios::binary);
  file.write(reinterpret_cast<const char*>(handshake.data()), static_cast<std::streamsize>(handshake.size()));
  file.close();
  return file ? 0 : 1;
}
