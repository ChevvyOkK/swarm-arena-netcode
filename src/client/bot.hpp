#pragma once
// A scripted player: chases nearby food, otherwise wanders between random
// waypoints. Used by the integration tests and the benchmark.
#include <cmath>
#include <limits>
#include <random>

#include "client.hpp"

namespace sa {

class Bot {
 public:
  Bot(const Client::Config& cfg, uint64_t seed) : client_(cfg), rng_(seed) {}

  bool open() { return client_.open(); }
  Client& client() { return client_; }
  const Client& client() const { return client_; }
  // While holding, the bot stops where it is (used to let state settle).
  void set_hold(bool hold) { hold_ = hold; }

  void update(Client::Clock::time_point now) {
    client_.update(now);
    if (!client_.joined() || !client_.predicted().valid) return;
    const auto& p = client_.predicted();
    if (hold_) {
      client_.set_target(p.x, p.y);
      return;
    }
    if (now < next_decision_) return;
    next_decision_ = now + std::chrono::milliseconds(300 + static_cast<int>(rng_() % 700));

    float best = std::numeric_limits<float>::max();
    float bx = 0, by = 0;
    bool found = false;
    for (const FoodQ& f : client_.latest_visible().food) {
      const float dx = dequantize(f.x) - p.x, dy = dequantize(f.y) - p.y;
      const float d = dx * dx + dy * dy;
      if (d < best) {
        best = d;
        bx = dequantize(f.x);
        by = dequantize(f.y);
        found = true;
      }
    }
    if (!found) {
      std::uniform_real_distribution<float> d(0.0f, kWorldSize);
      bx = d(rng_);
      by = d(rng_);
    }
    client_.set_target(bx, by);
  }

 private:
  Client client_;
  std::mt19937_64 rng_;
  bool hold_ = false;
  Client::Clock::time_point next_decision_{};
};

}  // namespace sa
