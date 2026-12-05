#include <chrono>
#include <fstream>
#include <iostream>
#include <string_view>
#include <thread>
#include <vector>

#include "client/bot.hpp"
#include "server/server.hpp"

namespace {
struct Sample {
  std::chrono::milliseconds elapsed;
  uint32_t tick;
  float predicted_x, predicted_y, snapshot_x, snapshot_y;
  double rtt, max_correction;
  uint64_t drops, reconciliations;
};
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3 || (std::string_view(argv[2]) != "clean" &&
                    std::string_view(argv[2]) != "impaired")) {
    std::cerr << "Usage: swarm_trace OUTPUT.csv clean|impaired\n";
    return 2;
  }
  std::ofstream out(argv[1]);
  if (!out) {
    std::cerr << "Cannot open the trace output file\n";
    return 1;
  }

  sa::Server server({});
  if (!server.start()) {
    std::cerr << "Cannot start the UDP server\n";
    return 1;
  }
  sa::Client::Config config;
  config.server = sa::Endpoint::loopback(server.port());
  if (std::string_view(argv[2]) == "impaired") {
    config.conditioner.loss = 0.20;
    config.conditioner.latency_ms = 80;
    config.conditioner.jitter_ms = 20;
  }
  sa::Bot bot(config, 1);
  if (!bot.open()) {
    std::cerr << "Cannot open the UDP client\n";
    return 1;
  }

  using namespace std::chrono_literals;
  const auto start = sa::Client::Clock::now();
  auto next_sample = start;
  std::vector<Sample> samples;
  for (auto now = start; now - start < 15s; now = sa::Client::Clock::now()) {
    bot.update(now);
    const auto& client = bot.client();
    const auto& predicted = client.predicted();
    if (now >= next_sample && client.joined() && predicted.valid) {
      next_sample = now + 33ms;
      for (const auto& player : client.latest_visible().players) {
        if (player.id != client.player_id()) continue;
        samples.push_back({std::chrono::duration_cast<std::chrono::milliseconds>(now - start),
                           client.latest_tick(), predicted.x, predicted.y, sa::dequantize(player.x),
                           sa::dequantize(player.y), client.rtt_ms(), client.stats().max_error,
                           client.transport().dropped_by_conditioner(), client.stats().reconciliations});
        break;
      }
    }
    std::this_thread::sleep_for(2ms);
  }
  server.stop();
  const auto& tick_times = server.tick_times_us();
  out << "elapsed_ms,tick,predicted_x,predicted_y,snapshot_x,snapshot_y,rtt_ms,"
         "conditioned_drops,reconciliations,max_correction,server_tick_us\n";
  for (const Sample& sample : samples) {
    // A fresh server starts at tick zero and records one duration per simulated tick.
    if (sample.tick == 0 || sample.tick > tick_times.size()) {
      std::cerr << "Missing a server duration for snapshot tick " << sample.tick << '\n';
      return 1;
    }
    out << sample.elapsed.count() << ',' << sample.tick << ',' << sample.predicted_x << ','
        << sample.predicted_y << ',' << sample.snapshot_x << ',' << sample.snapshot_y << ','
        << sample.rtt << ',' << sample.drops << ',' << sample.reconciliations << ','
        << sample.max_correction << ',' << tick_times[sample.tick - 1] << '\n';
  }
  out.close();
  if (!out || samples.empty()) {
    std::cerr << "No usable trace was written\n";
    return 1;
  }
  std::cout << "Recorded " << samples.size() << " samples over real loopback UDP\n";
}
