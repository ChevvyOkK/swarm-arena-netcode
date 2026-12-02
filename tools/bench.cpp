// Benchmark: starts the server in-process, connects N headless bots over real
// UDP sockets on loopback and measures, over a steady-state window:
//   * server tick time (simulation step + snapshot build + serialization,
//     excluding the sleep until the next tick): p50 / p95 / p99 / max
//   * network bandwidth per client (UDP payload bytes, both directions)
// Bots and server share the same machine, so the numbers include the CPU cost
// of the bots themselves (conservative for the server).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "client/bot.hpp"
#include "server/server.hpp"

using namespace sa;
using Clock = std::chrono::steady_clock;

namespace {

std::string cpu_model() {
  std::ifstream f("/proc/cpuinfo");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("model name", 0) == 0) {
      const auto pos = line.find(':');
      if (pos != std::string::npos) return line.substr(pos + 2);
    }
  }
  return "unknown";
}

std::string compiler() {
#if defined(__clang__)
  return std::string("clang ") + __clang_version__;
#elif defined(__GNUC__)
  return std::string("gcc ") + __VERSION__;
#elif defined(_MSC_VER)
  return "msvc " + std::to_string(_MSC_VER);
#else
  return "unknown";
#endif
}

double percentile(std::vector<float>& v, double p) {
  if (v.empty()) return 0.0;
  const size_t idx = static_cast<size_t>(p * (v.size() - 1) + 0.5);
  std::nth_element(v.begin(), v.begin() + static_cast<long>(idx), v.end());
  return v[idx];
}

}  // namespace

int main(int argc, char** argv) {
  int bots_n = 50, seconds = 20, warmup = 5;
  size_t threads = 0;
  bool lag = true;
  std::string json_path;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--bots") && i + 1 < argc) bots_n = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--warmup") && i + 1 < argc) warmup = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--threads") && i + 1 < argc) threads = static_cast<size_t>(std::atoi(argv[++i]));
    else if (!std::strcmp(argv[i], "--lag-comp") && i + 1 < argc) lag = std::atoi(argv[++i]) != 0;
    else if (!std::strcmp(argv[i], "--json") && i + 1 < argc) json_path = argv[++i];
  }

  Server::Config scfg;
  scfg.serialize_threads = threads;
  scfg.lag_compensation = lag;
  scfg.max_clients = 2048;
  Server server(scfg);
  if (!server.start()) {
    std::fprintf(stderr, "server failed to start\n");
    return 1;
  }

  std::vector<std::unique_ptr<Bot>> bots;
  for (int i = 0; i < bots_n; ++i) {
    Client::Config cc;
    cc.server = Endpoint::loopback(server.port());
    cc.name = "b" + std::to_string(i);
    cc.seed = static_cast<uint64_t>(i) + 1;
    bots.push_back(std::make_unique<Bot>(cc, 100 + static_cast<uint64_t>(i)));
    if (!bots.back()->open()) {
      std::fprintf(stderr, "socket open failed at bot %d\n", i);
      return 1;
    }
  }

  // Bots are driven by a few threads; each sweeps its slice every ~8 ms. (A 2 ms sweep
// made the bots busy-poll hundreds of thousands of empty recv() calls per second
// and saturate the 4-vCPU runner, which starved the clients, not the server.)
  const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  const int drivers = static_cast<int>(std::max(1u, std::min(4u, hw / 2)));
  std::atomic<bool> run{true};
  std::vector<std::thread> pool;
  for (int d = 0; d < drivers; ++d) {
    pool.emplace_back([&, d] {
      while (run.load()) {
        const auto now = Clock::now();
        for (int i = d; i < bots_n; i += drivers) bots[static_cast<size_t>(i)]->update(now);
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
      }
    });
  }

  auto all_joined = [&] {
    for (auto& b : bots) {
      // Reading client state across threads is racy by design here (monitoring only).
      if (!b->client().joined()) return false;
    }
    return true;
  };
  const auto join_deadline = Clock::now() + std::chrono::seconds(60);
  while (!all_joined() && Clock::now() < join_deadline) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const bool joined = all_joined();
  std::this_thread::sleep_for(std::chrono::seconds(warmup));

  const size_t n0 = server.ticks_recorded();
  const uint64_t tx0 = server.bytes_sent(), rx0 = server.bytes_received();
  const uint64_t prx0 = server.packets_received(), ptx0 = server.packets_sent();
  const auto t0 = Clock::now();
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  const size_t n1 = server.ticks_recorded();
  const uint64_t tx1 = server.bytes_sent(), rx1 = server.bytes_received();
  const uint64_t prx1 = server.packets_received(), ptx1 = server.packets_sent();
  const double elapsed = std::chrono::duration<double>(Clock::now() - t0).count();
  const size_t connected = server.connection_count();
  const uint64_t dropped_inputs = server.dropped_inputs();

  run.store(false);
  for (auto& t : pool) t.join();
  server.stop();

  size_t active = 0, backlog = 0;
  uint64_t deaths = 0, reconnects = 0;
  for (auto& b : bots) {
    const Client& c = b->client();
    if (c.joined() && c.predicted().valid) ++active;
    backlog += c.reliable_in_flight();
    deaths += c.stats().deaths;
    reconnects += c.stats().reconnects;
  }
  std::printf("clients active at end: %zu/%d, total deaths during run: %llu, reconnects: %llu, reliable backlog (sum): %zu\n",
              active, bots_n, static_cast<unsigned long long>(deaths), static_cast<unsigned long long>(reconnects), backlog);

  std::vector<float> ticks(server.tick_times_us().begin() + static_cast<long>(n0),
                           server.tick_times_us().begin() + static_cast<long>(n1));
  double sum = 0;
  size_t over = 0;
  for (float t : ticks) {
    sum += t;
    if (t > kTickDt * 1e6) ++over;
  }
  const double mean = ticks.empty() ? 0 : sum / ticks.size();
  const double p50 = percentile(ticks, 0.50), p95 = percentile(ticks, 0.95), p99 = percentile(ticks, 0.99);
  const double pmax = ticks.empty() ? 0 : *std::max_element(ticks.begin(), ticks.end());
  const double down_bps = static_cast<double>(tx1 - tx0) / elapsed / bots_n;
  const double up_pps = static_cast<double>(prx1 - prx0) / elapsed / bots_n;
  const double down_pps = static_cast<double>(ptx1 - ptx0) / elapsed / bots_n;
  const double up_bps = static_cast<double>(rx1 - rx0) / elapsed / bots_n;

  std::printf("bots=%d connected=%zu all_joined=%d threads=%zu lag_comp=%d window=%.1fs ticks=%zu\n", bots_n,
              connected, joined ? 1 : 0, threads, lag ? 1 : 0, elapsed, ticks.size());
  std::printf("tick time us: mean=%.1f p50=%.1f p95=%.1f p99=%.1f max=%.1f over_budget(33333us)=%zu\n", mean, p50,
              p95, p99, pmax, over);
  std::printf("bandwidth per client: server->client %.0f B/s (%.2f kbit/s), client->server %.0f B/s\n", down_bps,
              down_bps * 8 / 1000.0, up_bps);
  std::printf("packets per client per second: server->client %.1f, client->server %.1f (ideal: 30 each; lower client->server means the load generator is saturated)\n", down_pps, up_pps);
  std::printf("dropped_inputs=%llu cpu=\"%s\" hw_threads=%u compiler=\"%s\"\n",
              static_cast<unsigned long long>(dropped_inputs), cpu_model().c_str(), hw, compiler().c_str());

  if (!json_path.empty()) {
    std::ofstream out(json_path, std::ios::app);
    char buf[1024];
    std::snprintf(buf, sizeof(buf),
                  "{\"bots\":%d,\"connected\":%zu,\"all_joined\":%s,\"serialize_threads\":%zu,\"lag_comp\":%s,"
                  "\"window_s\":%.1f,\"ticks\":%zu,\"tick_us\":{\"mean\":%.1f,\"p50\":%.1f,\"p95\":%.1f,"
                  "\"p99\":%.1f,\"max\":%.1f,\"over_budget\":%zu},\"down_Bps_per_client\":%.0f,"
                  "\"up_Bps_per_client\":%.0f,\"down_pps\":%.1f,\"up_pps\":%.1f,\"dropped_inputs\":%llu,\"hw_threads\":%u,\"cpu\":\"%s\","
                  "\"compiler\":\"%s\"}\n",
                  bots_n, connected, joined ? "true" : "false", threads, lag ? "true" : "false", elapsed,
                  ticks.size(), mean, p50, p95, p99, pmax, over, down_bps, up_bps, down_pps, up_pps,
                  static_cast<unsigned long long>(dropped_inputs), hw, cpu_model().c_str(), compiler().c_str());
    out << buf;
  }
  return joined ? 0 : 2;
}
