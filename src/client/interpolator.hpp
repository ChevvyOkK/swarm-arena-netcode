#pragma once
// Entity interpolation: remote players are drawn kInterpDelayTicks (100 ms)
// in the past, interpolating between the two snapshots that bracket the
// render time. Gaps from lost snapshots are bridged by lerping across them.
#include <algorithm>
#include <cstdint>
#include <deque>
#include <vector>

#include "../common/game.hpp"
#include "../common/snapshot.hpp"

namespace sa {

class Interpolator {
 public:
  void clear() { buf_.clear(); }

  void push(uint32_t tick, const VisibleSet& v) {
    auto it = std::lower_bound(buf_.begin(), buf_.end(), tick,
                               [](const Entry& e, uint32_t t) { return e.tick < t; });
    if (it != buf_.end() && it->tick == tick) return;
    buf_.insert(it, Entry{tick, v.players});
    while (buf_.size() > 32) buf_.pop_front();
  }

  // Position of player `id` at fractional server tick `t`. Clamps to the
  // buffered range (no extrapolation). False if the player is unknown.
  bool sample(uint16_t id, double t, float& x, float& y) const {
    if (buf_.empty()) return false;
    const Entry* a = nullptr;  // newest entry with tick <= t
    const Entry* b = nullptr;  // oldest entry with tick > t
    for (const Entry& e : buf_) {
      if (e.tick <= t) a = &e;
      else {
        b = &e;
        break;
      }
    }
    const PlayerQ* pa = a ? find(*a, id) : nullptr;
    const PlayerQ* pb = b ? find(*b, id) : nullptr;
    if (pa && pb) {
      const double u = (t - a->tick) / static_cast<double>(b->tick - a->tick);
      x = static_cast<float>(dequantize(pa->x) + (dequantize(pb->x) - dequantize(pa->x)) * u);
      y = static_cast<float>(dequantize(pa->y) + (dequantize(pb->y) - dequantize(pa->y)) * u);
      return true;
    }
    const PlayerQ* p = pa ? pa : pb;
    if (!p) return false;
    x = dequantize(p->x);
    y = dequantize(p->y);
    return true;
  }

  uint32_t newest_tick() const { return buf_.empty() ? 0 : buf_.back().tick; }
  size_t size() const { return buf_.size(); }

 private:
  struct Entry {
    uint32_t tick;
    std::vector<PlayerQ> players;
  };
  static const PlayerQ* find(const Entry& e, uint16_t id) {
    auto it = std::lower_bound(e.players.begin(), e.players.end(), id,
                               [](const PlayerQ& p, uint16_t k) { return p.id < k; });
    return (it != e.players.end() && it->id == id) ? &*it : nullptr;
  }
  std::deque<Entry> buf_;
};

}  // namespace sa
