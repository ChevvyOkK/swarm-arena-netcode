#pragma once
// Minimal test framework (no external dependency): TEST(name), CHECK(expr).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace minitest {

struct Case {
  const char* name;
  void (*fn)();
};
inline std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}
struct Registrar {
  Registrar(const char* n, void (*f)()) { registry().push_back({n, f}); }
};
inline int& failures() {
  static int f = 0;
  return f;
}
inline int& checks() {
  static int c = 0;
  return c;
}

// Polls `pred` every 5 ms until it is true or the timeout expires.
inline bool wait_until(const std::function<bool()>& pred, int timeout_ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return pred();
}

}  // namespace minitest

#define TEST(name)                                                  \
  static void test_##name();                                        \
  static minitest::Registrar reg_##name(#name, &test_##name);       \
  static void test_##name()

#define CHECK(expr)                                                         \
  do {                                                                      \
    ++minitest::checks();                                                   \
    if (!(expr)) {                                                          \
      ++minitest::failures();                                               \
      std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
    }                                                                       \
  } while (0)

#define CHECK_NEAR(a, b, tol)                                                          \
  do {                                                                                 \
    ++minitest::checks();                                                              \
    const double va_ = static_cast<double>(a), vb_ = static_cast<double>(b);           \
    if (!(std::fabs(va_ - vb_) <= (tol))) {                                            \
      ++minitest::failures();                                                          \
      std::printf("  FAIL %s:%d: %s ~ %s (%g vs %g, tol %g)\n", __FILE__, __LINE__, #a, \
                  #b, va_, vb_, static_cast<double>(tol));                             \
    }                                                                                  \
  } while (0)
