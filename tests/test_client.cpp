#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>

#include "../src/client/bot.hpp"
#include "../src/client/interpolator.hpp"
#include "../src/client/predictor.hpp"
#include "../src/server/server.hpp"
#include "../src/server/simulation.hpp"
#include "minitest.hpp"

using namespace sa;
using Clock = std::chrono::steady_clock;

namespace {
InputCmd cmd(uint32_t seq, float tx, float ty, uint32_t view_tick = 0) {
  InputCmd c;
  c.seq = seq;
  c.tx = quantize(tx);
  c.ty = quantize(ty);
  c.view_tick = view_tick;
  return c;
}
}  // namespace

// ---------------------------------------------------------------- prediction

TEST(predictor_replays_unacked_inputs_and_converges) {
  // "Server" processes inputs 1..12; the client has already predicted 1..20.
  float sx = 100, sy = 100;
  float cx = 100, cy = 100;
  Predictor p;
  p.reconcile(100, 100, kBaseRadius, 0);  // first authoritative state
  for (uint32_t s = 1; s <= 20; ++s) {
    const InputCmd c = cmd(s, 900, 400);
    p.apply_input(c);
    step_move(cx, cy, dequantize(c.tx), dequantize(c.ty), kBaseRadius);
    if (s <= 12) step_move(sx, sy, dequantize(c.tx), dequantize(c.ty), kBaseRadius);
  }
  CHECK(p.pending().size() == 20);
  const float err = p.reconcile(sx, sy, kBaseRadius, 12);
  CHECK_NEAR(err, 0.0, 1e-3);                   // deterministic rules -> no visible correction
  CHECK(p.pending().size() == 8);               // 13..20 are still in flight
  CHECK_NEAR(p.state().x, cx, 1e-3);
  CHECK_NEAR(p.state().y, cy, 1e-3);
  p.reconcile(cx, cy, kBaseRadius, 20);
  CHECK(p.pending().empty());
}

TEST(predictor_corrects_misprediction) {
  Predictor p;
  p.reconcile(500, 500, 20.0f, 0);
  for (uint32_t s = 1; s <= 6; ++s) p.apply_input(cmd(s, 1500, 500));
  const float predicted_x = p.state().x;  // predicted with radius 20 (speed 6/step)
  // Server says: you are much bigger (radius 80 -> half speed) and were pushed back.
  float sx = 480, sy = 500;
  for (uint32_t s = 1; s <= 3; ++s) step_move(sx, sy, 1500, 500, 80.0f);
  float ex = sx, ey = sy;  // expected after replaying 4..6 with the server's radius
  for (uint32_t s = 4; s <= 6; ++s) step_move(ex, ey, 1500, 500, 80.0f);
  const float err = p.reconcile(sx, sy, 80.0f, 3);
  CHECK(err > 10.0f);  // a visible correction happened
  CHECK_NEAR(p.state().x, ex, 1e-3);
  CHECK_NEAR(p.state().y, ey, 1e-3);
  CHECK(std::fabs(p.state().x - predicted_x) > 10.0f);
}

TEST(interpolator_lerps_between_snapshots) {
  Interpolator in;
  auto snap = [](uint16_t id, float x) {
    VisibleSet v;
    v.players.push_back(PlayerQ{id, quantize(x), quantize(100), 400});
    return v;
  };
  in.push(10, snap(7, 100));
  in.push(12, snap(7, 200));  // tick 11 was lost: lerp across the gap
  in.push(11, snap(7, 140));  // arrives late / out of order, is inserted in order
  float x, y;
  CHECK(in.sample(7, 10.0, x, y));
  CHECK_NEAR(x, 100, 0.06);
  CHECK(in.sample(7, 10.5, x, y));
  CHECK_NEAR(x, 120, 0.06);
  CHECK(in.sample(7, 11.5, x, y));
  CHECK_NEAR(x, 170, 0.06);
  CHECK(in.sample(7, 99.0, x, y));  // beyond the buffer: clamp, no extrapolation
  CHECK_NEAR(x, 200, 0.06);
  CHECK(in.sample(7, 1.0, x, y));   // before the buffer: clamp to the oldest
  CHECK_NEAR(x, 100, 0.06);
  CHECK(!in.sample(8, 10.5, x, y));  // unknown entity
  CHECK(in.newest_tick() == 12);
  for (uint32_t t = 20; t < 80; ++t) in.push(t, snap(7, 1));
  CHECK(in.size() <= 32);  // bounded memory
}

// ------------------------------------------------------------ lag compensation

namespace {
// Eater (big enough, with a session so its view_tick counts) and a victim that
// stood within reach until tick 5 and then ran away. The eater only "becomes
// big enough" at tick 6, while having seen the victim at tick `view` on screen.
bool run_lagcomp_scenario(bool lag_comp, uint32_t view_tick) {
  SimConfig cfg;
  cfg.lag_compensation = lag_comp;
  Simulation sim(cfg);
  sim.debug_clear_food();
  std::vector<SimOut> out;
  const uint16_t eater = sim.debug_spawn(1000, 1000, 20, 1);
  const uint16_t victim = sim.debug_spawn(1030, 1000, 20, 2);
  for (int t = 1; t <= 5; ++t) sim.tick(out);  // equal sizes: nobody eats
  sim.debug_set(victim, 1300, 1000, 20);        // victim has moved away (tick 6 positions)
  sim.debug_set(eater, 1000, 1000, 40);         // eater can eat now
  InputCmd c = cmd(1, 1000, 1000, view_tick);   // input carries the eater's rendered tick
  sim.on_input(1, &c, 1, 0);
  sim.tick(out);  // tick 6
  float x, y, r;
  return !sim.debug_player(victim, x, y, r);  // true = victim was eaten
}
}  // namespace

TEST(lag_compensation_rewinds_victim_to_eater_view) {
  // Eater was looking at tick 3, where the victim was still 30 units away.
  CHECK(run_lagcomp_scenario(true, 3));
  // Same input without lag compensation: the victim is already out of reach.
  CHECK(!run_lagcomp_scenario(false, 3));
  // View at the current tick (no lag) behaves like plain authoritative logic.
  CHECK(!run_lagcomp_scenario(true, 6));
}

TEST(lag_compensation_rewind_is_capped) {
  // Claiming a view far in the past is clamped to kMaxRewindTicks (here the
  // history no longer contains the victim near the eater, so no free kill).
  SimConfig cfg;
  Simulation sim(cfg);
  sim.debug_clear_food();
  std::vector<SimOut> out;
  const uint16_t eater = sim.debug_spawn(1000, 1000, 20, 1);
  const uint16_t victim = sim.debug_spawn(1030, 1000, 20, 2);
  for (int t = 1; t <= 4; ++t) sim.tick(out);
  sim.debug_set(victim, 1300, 1000, 20);
  for (int t = 5; t <= 20; ++t) sim.tick(out);  // victim far away for 16 ticks
  sim.debug_set(eater, 1000, 1000, 40);
  InputCmd c = cmd(1, 1000, 1000, 2);  // claims to have seen tick 2 (18 ticks ago > cap)
  sim.on_input(1, &c, 1, 0);
  sim.tick(out);
  float x, y, r;
  CHECK(sim.debug_player(victim, x, y, r));  // still alive
}

// ------------------------------------------------------- end-to-end networking

namespace {

void pump(std::vector<std::unique_ptr<Bot>>& bots, int ms, const std::function<bool()>& stop = nullptr) {
  const auto end = Clock::now() + std::chrono::milliseconds(ms);
  while (Clock::now() < end) {
    const auto now = Clock::now();
    for (auto& b : bots) b->update(now);
    if (stop && stop()) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

struct ConvergenceReport {
  int evaluated = 0;
  double worst_final_error = 0.0;
  double worst_mean_correction = 0.0;
  double worst_max_correction = 0.0;
  uint64_t min_snapshots = ~0ULL;
  uint64_t dropped_by_conditioner = 0;
};

void run_convergence(double loss, ConvergenceReport& rep) {
  constexpr int kBots = 8;
  Server::Config scfg;
  scfg.publish_snapshots = true;
  Server server(scfg);
  CHECK(server.start());

  std::vector<std::unique_ptr<Bot>> bots;
  for (int i = 0; i < kBots; ++i) {
    Client::Config cc;
    cc.server = Endpoint::loopback(server.port());
    cc.name = "bot" + std::to_string(i);
    cc.conditioner.loss = loss;
    cc.conditioner.latency_ms = 40;  // per direction -> ~80 ms RTT
    cc.conditioner.jitter_ms = 10;
    cc.conditioner.seed = 1000 + static_cast<uint64_t>(i) * 77;
    cc.seed = static_cast<uint64_t>(i) + 1;
    bots.push_back(std::make_unique<Bot>(cc, 500 + static_cast<uint64_t>(i)));
    CHECK(bots.back()->open());
  }

  // Everyone connects, joins and receives a first authoritative state.
  pump(bots, 15000, [&] {
    for (auto& b : bots)
      if (!(b->client().joined() && b->client().predicted().valid)) return false;
    return true;
  });
  for (auto& b : bots) CHECK(b->client().joined() && b->client().predicted().valid);

  pump(bots, 6000);                                  // everyone moves (prediction is exercised)
  for (auto& b : bots) b->set_hold(true);
  pump(bots, 2500);                                  // everyone stops; in-flight inputs drain

  // Freeze the clients, then compare with the server's authoritative state.
  uint32_t server_tick = server.current_tick();
  WorldSnapshot truth_now;
  CHECK(server.snapshot_at(server_tick, truth_now));
  for (auto& b : bots) {
    Client& c = b->client();
    if (!c.joined() || !c.predicted().valid || c.latest_tick() == 0) continue;
    ++rep.evaluated;

    // 1. No desync: the reconstructed (delta-decoded) view equals the server's
    //    world filtered through interest management, bit for bit.
    WorldSnapshot truth;
    CHECK(server.snapshot_at(c.latest_tick(), truth));
    CHECK(compute_visible(truth, c.player_id()) == c.latest_visible());

    // 2. Predicted state is within tolerance of the authoritative state.
    for (const PlayerQ& p : truth_now.players) {
      if (p.id != c.player_id()) continue;
      const double dx = c.predicted().x - dequantize(p.x), dy = c.predicted().y - dequantize(p.y);
      rep.worst_final_error = std::max(rep.worst_final_error, std::sqrt(dx * dx + dy * dy));
    }

    // 3. Interpolation clock sits ~100 ms (3 ticks) behind the newest snapshot.
    CHECK_NEAR(c.render_tick(), static_cast<double>(c.latest_tick()) - kInterpDelayTicks, 3.0);

    const Client::Stats& st = c.stats();
    CHECK(st.malformed == 0);
    if (st.reconciliations > 0) {
      rep.worst_mean_correction = std::max(rep.worst_mean_correction, st.sum_error / st.reconciliations);
      rep.worst_max_correction = std::max(rep.worst_max_correction, st.max_error);
    }
    rep.min_snapshots = std::min(rep.min_snapshots, st.snapshots_applied);
    rep.dropped_by_conditioner += c.transport().dropped_by_conditioner();
  }
  server.stop();
  std::printf("    loss=%.0f%% bots=%d evaluated=%d final_err_max=%.3f mean_correction_max=%.3f "
              "max_correction=%.3f min_snapshots=%llu conditioner_drops=%llu\n",
              loss * 100, kBots, rep.evaluated, rep.worst_final_error, rep.worst_mean_correction,
              rep.worst_max_correction, static_cast<unsigned long long>(rep.min_snapshots),
              static_cast<unsigned long long>(rep.dropped_by_conditioner));
}

void check_convergence(double loss) {
  ConvergenceReport rep;
  run_convergence(loss, rep);
  CHECK(rep.evaluated >= 6);                    // at most 2 of 8 bots may have just died/respawned
  CHECK(rep.worst_final_error < 2.0);           // predicted == server after settling
  CHECK(rep.worst_mean_correction < 1.0);       // reconciliation corrections stay tiny on average
  CHECK(rep.worst_max_correction < 40.0);       // and bounded even in the worst case
  CHECK(rep.min_snapshots > 80);                // the stream kept flowing
  if (loss > 0) CHECK(rep.dropped_by_conditioner > 0);  // loss really was simulated
}

}  // namespace

TEST(integ_convergence_loss_0_percent) { check_convergence(0.0); }
TEST(integ_convergence_loss_5_percent) { check_convergence(0.05); }
TEST(integ_convergence_loss_20_percent) { check_convergence(0.20); }

TEST(integ_reconnect_resumes_same_player) {
  Server::Config scfg;
  scfg.timeout_ms = 600;
  scfg.grace_ms = 8000;
  scfg.publish_snapshots = true;
  Server server(scfg);
  CHECK(server.start());

  std::vector<std::unique_ptr<Bot>> bots;
  Client::Config cc;
  cc.server = Endpoint::loopback(server.port());
  cc.timeout_ms = 600;
  bots.push_back(std::make_unique<Bot>(cc, 1));
  CHECK(bots[0]->open());
  Client& c = bots[0]->client();

  pump(bots, 8000, [&] { return c.joined() && c.predicted().valid && c.stats().snapshots_applied > 10; });
  CHECK(c.joined());
  const uint16_t id = c.player_id();
  CHECK(id != 0);

  c.set_blackhole(true);  // network outage: both sides time out
  pump(bots, 1800);
  CHECK(server.connection_count() == 0);
  CHECK(c.stats().reconnects >= 1);
  WorldSnapshot snap;
  CHECK(server.snapshot_at(server.current_tick(), snap));
  bool still_in_world = false;
  for (const PlayerQ& p : snap.players) still_in_world |= (p.id == id);
  CHECK(still_in_world);  // the entity is parked, not deleted

  c.set_blackhole(false);
  pump(bots, 8000, [&] { return c.joined() && c.predicted().valid && c.stats().snapshots_applied > 5; });
  CHECK(c.joined());
  CHECK(c.player_id() == id);  // resumed the same entity via the resume key
  CHECK(server.connection_count() == 1);
  server.stop();
}
