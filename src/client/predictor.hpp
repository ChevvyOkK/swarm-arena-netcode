#pragma once
// Client-side prediction + server reconciliation.
//
// The client applies every local input immediately (prediction) and keeps it
// in a pending list until the server reports, via last_input_seq in a
// snapshot, that it has been processed. On each snapshot the client resets
// its state to the authoritative one and replays the still-pending inputs on
// top of it. Because server and client run the same step_move() on the same
// quantized inputs, the replayed state converges to the server's.
#include <cmath>
#include <deque>

#include "../common/game.hpp"
#include "../server/simulation.hpp"  // InputCmd

namespace sa {

class Predictor {
 public:
  struct State {
    float x = 0, y = 0, radius = kBaseRadius;
    bool valid = false;
  };

  void reset() {
    state_ = State{};
    pending_.clear();
  }

  // Predict one local input (no-op until the first authoritative state).
  void apply_input(const InputCmd& c) {
    if (!state_.valid) return;
    step(state_, c);
    pending_.push_back(c);
    if (pending_.size() > 128) pending_.pop_front();
  }

  // Reconcile with the authoritative state. Returns the correction distance
  // (how far the old prediction was from the new, replayed one).
  float reconcile(float sx, float sy, float sradius, uint32_t last_input_seq) {
    while (!pending_.empty() && pending_.front().seq <= last_input_seq) pending_.pop_front();
    State s;
    s.x = sx;
    s.y = sy;
    s.radius = sradius;
    s.valid = true;
    for (const InputCmd& c : pending_) step(s, c);
    float err = 0.0f;
    if (state_.valid) {
      const float dx = state_.x - s.x, dy = state_.y - s.y;
      err = std::sqrt(dx * dx + dy * dy);
    }
    state_ = s;
    return err;
  }

  const State& state() const { return state_; }
  const std::deque<InputCmd>& pending() const { return pending_; }

 private:
  static void step(State& s, const InputCmd& c) {
    step_move(s.x, s.y, dequantize(c.tx), dequantize(c.ty), s.radius);
  }
  State state_;
  std::deque<InputCmd> pending_;
};

}  // namespace sa
