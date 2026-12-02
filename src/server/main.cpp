#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "server.hpp"

namespace {
volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }
}  // namespace

int main(int argc, char** argv) {
  sa::Server::Config cfg;
  cfg.port = 7777;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--port") && i + 1 < argc) cfg.port = static_cast<uint16_t>(std::atoi(argv[++i]));
    else if (!std::strcmp(argv[i], "--timeout-ms") && i + 1 < argc) cfg.timeout_ms = std::atoi(argv[++i]);
  }
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  sa::Server server(cfg);
  if (!server.start()) {
    std::fprintf(stderr, "failed to bind UDP port %u\n", cfg.port);
    return 1;
  }
  std::printf("swarm-arena-netcode server listening on UDP :%u\n", server.port());
  while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  server.stop();
  return 0;
}
