#include <cstdio>
#include <cstring>
#include <string>

#include "minitest.hpp"

// Usage: sa_tests [--list] [--filter substr] [--exclude substr]
int main(int argc, char** argv) {
  std::string filter, exclude;
  bool list = false;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--list")) list = true;
    else if (!std::strcmp(argv[i], "--filter") && i + 1 < argc) filter = argv[++i];
    else if (!std::strcmp(argv[i], "--exclude") && i + 1 < argc) exclude = argv[++i];
  }
  int ran = 0, failed = 0;
  for (const auto& c : minitest::registry()) {
    const std::string name = c.name;
    if (!filter.empty() && name.find(filter) == std::string::npos) continue;
    if (!exclude.empty() && name.find(exclude) != std::string::npos) continue;
    if (list) {
      std::printf("%s\n", c.name);
      continue;
    }
    const int before = minitest::failures();
    const auto t0 = std::chrono::steady_clock::now();
    c.fn();
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const bool ok = minitest::failures() == before;
    std::printf("[%s] %s (%.0f ms)\n", ok ? " OK " : "FAIL", c.name, ms);
    std::fflush(stdout);
    ++ran;
    if (!ok) ++failed;
  }
  if (list) return 0;
  std::printf("\n%d tests run, %d failed, %d assertions\n", ran, failed, minitest::checks());
  return failed == 0 ? 0 : 1;
}
