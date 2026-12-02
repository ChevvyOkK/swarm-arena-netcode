#pragma once
// Game rules shared by the server simulation and the client-side prediction.
// They are ported from the original Rust swarm-arena-server (agar.io-like
// world: eat food to grow, bigger players eat smaller ones, bigger = slower).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace sa {

constexpr float kWorldSize = 3000.0f;
constexpr float kBaseRadius = 20.0f;
constexpr float kFoodRadius = 5.0f;
constexpr float kFoodGrowth = 1.0f;
constexpr int kFoodCount = 200;
constexpr float kEatSizeRatio = 1.15f;  // eater must be 15% bigger
constexpr float kBaseSpeed = 6.0f;      // units per simulation step at kBaseRadius
constexpr float kEatGainFactor = 0.5f;  // eater gains half of victim radius
// Deviations from the original Rust rules (found by the 200/500-bot benchmark: without them one
// player grows without bound and the world degenerates into constant death/respawn):
constexpr float kMaxRadius = 200.0f;      // radius cap
constexpr uint32_t kSpawnProtectTicks = 60;  // a freshly spawned player cannot be eaten for 2 s

constexpr int kTickHz = 30;
constexpr double kTickDt = 1.0 / kTickHz;
constexpr int kInterpDelayTicks = 3;  // 3 ticks at 30 Hz = 100 ms interpolation buffer

// Interest management / snapshot limits (see docs/protocol.md).
constexpr float kViewRadius = 600.0f;
constexpr size_t kMaxVisiblePlayers = 64;
constexpr size_t kMaxVisibleFood = 48;
constexpr size_t kSnapshotRing = 64;      // server keeps this many ticks of snapshots
constexpr uint32_t kBaselineMaxAge = 32;  // delta baselines older than this fall back to full
constexpr uint32_t kMaxRewindTicks = 10;  // lag compensation cap (~333 ms)
constexpr size_t kMaxInputsPerPacket = 8;

// Positions and radii travel as uint16 in units of 0.05 (world 3000 -> 60000).
constexpr float kQuantum = 0.05f;
inline uint16_t quantize(float v) {
  const float q = v / kQuantum + 0.5f;
  if (q <= 0.0f) return 0;
  if (q >= 65535.0f) return 65535;
  return static_cast<uint16_t>(q);
}
inline float dequantize(uint16_t q) { return static_cast<float>(q) * kQuantum; }

// One simulation step for one player. Identical code runs on the server (when
// it consumes an input) and on the client (prediction), which is what makes
// reconciliation converge.
inline void step_move(float& x, float& y, float tx, float ty, float radius) {
  const float dx = tx - x;
  const float dy = ty - y;
  const float dist = std::sqrt(dx * dx + dy * dy);
  const float speed = kBaseSpeed * std::sqrt(kBaseRadius / radius);
  if (dist > speed) {
    x += dx / dist * speed;
    y += dy / dist * speed;
  } else {
    x = tx;
    y = ty;
  }
  x = std::min(std::max(x, 0.0f), kWorldSize);
  y = std::min(std::max(y, 0.0f), kWorldSize);
}

}  // namespace sa
