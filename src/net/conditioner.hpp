#pragma once
// Network conditioner: simulates latency, jitter and packet loss.
// The core is a pure, time-parameterised queue so it can be unit-tested
// deterministically; Transport (transport.hpp) plugs it into real sockets.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>
#include <utility>
#include <vector>

namespace sa {

struct ConditionerConfig {
  double loss = 0.0;    // probability [0,1] that a packet is dropped
  int latency_ms = 0;   // base one-way delay
  int jitter_ms = 0;    // extra uniform delay in [0, jitter_ms] (causes reordering)
  uint64_t seed = 0x5eed;
  bool enabled() const { return loss > 0.0 || latency_ms > 0 || jitter_ms > 0; }
};

template <class Pkt>
class Conditioner {
 public:
  using Clock = std::chrono::steady_clock;

  explicit Conditioner(const ConditionerConfig& cfg) : cfg_(cfg), rng_(cfg.seed) {}

  // Live re-tuning (keeps queued packets and the RNG state).
  void set_config(const ConditionerConfig& cfg) {
    const uint64_t seed = cfg_.seed;
    cfg_ = cfg;
    cfg_.seed = seed;
  }

  // Returns false if the packet was dropped.
  bool submit(Pkt p, Clock::time_point now) {
    ++submitted_;
    if (cfg_.loss > 0.0 && uniform() < cfg_.loss) {
      ++dropped_;
      return false;
    }
    double delay_ms = cfg_.latency_ms;
    if (cfg_.jitter_ms > 0) delay_ms += uniform() * cfg_.jitter_ms;
    const auto due =
        now + std::chrono::duration_cast<Clock::duration>(
                  std::chrono::duration<double, std::milli>(delay_ms));
    heap_.push_back(Item{due, order_++, std::move(p)});
    std::push_heap(heap_.begin(), heap_.end(), Later{});
    return true;
  }

  // Pops the earliest packet whose delivery time has been reached.
  bool pop_due(Clock::time_point now, Pkt& out) {
    if (heap_.empty() || heap_.front().due > now) return false;
    std::pop_heap(heap_.begin(), heap_.end(), Later{});
    out = std::move(heap_.back().pkt);
    heap_.pop_back();
    return true;
  }

  size_t pending() const { return heap_.size(); }
  uint64_t submitted() const { return submitted_; }
  uint64_t dropped() const { return dropped_; }

 private:
  struct Item {
    Clock::time_point due;
    uint64_t order;
    Pkt pkt;
  };
  struct Later {
    bool operator()(const Item& a, const Item& b) const {
      if (a.due != b.due) return a.due > b.due;
      return a.order > b.order;
    }
  };
  double uniform() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng_); }

  ConditionerConfig cfg_;
  std::mt19937_64 rng_;
  std::vector<Item> heap_;
  uint64_t order_ = 0;
  uint64_t submitted_ = 0;
  uint64_t dropped_ = 0;
};

}  // namespace sa
