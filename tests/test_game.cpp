#include <algorithm>
#include <atomic>
#include <random>
#include <set>
#include <thread>

#include "../src/client/client.hpp"
#include "../src/common/snapshot.hpp"
#include "../src/server/server.hpp"
#include "../src/server/simulation.hpp"
#include "../src/server/spsc_queue.hpp"
#include "../src/server/thread_pool.hpp"
#include "minitest.hpp"

using namespace sa;
using Clock = std::chrono::steady_clock;

namespace {

WorldSnapshot random_world(std::mt19937& rng, size_t n_players, size_t n_food) {
  WorldSnapshot s;
  s.tick = 1;
  std::set<uint16_t> ids;
  while (ids.size() < n_players) ids.insert(static_cast<uint16_t>(1 + rng() % 4000));
  for (uint16_t id : ids) {
    s.players.push_back(PlayerQ{id, static_cast<uint16_t>(rng() % 60000),
                                static_cast<uint16_t>(rng() % 60000),
                                static_cast<uint16_t>(400 + rng() % 400)});
  }
  std::set<uint16_t> fids;
  while (fids.size() < n_food) fids.insert(static_cast<uint16_t>(1 + rng() % 4000));
  for (uint16_t id : fids) {
    s.food.push_back(FoodQ{id, static_cast<uint16_t>(rng() % 60000), static_cast<uint16_t>(rng() % 60000)});
  }
  return s;
}

// Move a few players, remove some, add some; keeps vectors sorted by id.
WorldSnapshot mutate(const WorldSnapshot& in, std::mt19937& rng) {
  WorldSnapshot s = in;
  s.tick = in.tick + 1;
  for (auto& p : s.players) {
    if (rng() % 3 == 0) p.x = static_cast<uint16_t>(p.x + static_cast<int>(rng() % 200) - 100);
    if (rng() % 3 == 0) p.y = static_cast<uint16_t>(p.y + static_cast<int>(rng() % 200) - 100);
    if (rng() % 20 == 0) p.r = static_cast<uint16_t>(p.r + 20);
  }
  if (!s.players.empty() && rng() % 2) s.players.erase(s.players.begin() + rng() % s.players.size());
  PlayerQ np{static_cast<uint16_t>(5000 + rng() % 100), 100, 200, 500};
  if (std::none_of(s.players.begin(), s.players.end(), [&](const PlayerQ& p) { return p.id == np.id; })) {
    s.players.push_back(np);
    std::sort(s.players.begin(), s.players.end(), [](const PlayerQ& a, const PlayerQ& b) { return a.id < b.id; });
  }
  if (!s.food.empty() && rng() % 2) s.food.erase(s.food.begin() + rng() % s.food.size());
  FoodQ nf{static_cast<uint16_t>(6000 + rng() % 100), 321, 654};
  if (std::none_of(s.food.begin(), s.food.end(), [&](const FoodQ& f) { return f.id == nf.id; })) {
    s.food.push_back(nf);
    std::sort(s.food.begin(), s.food.end(), [](const FoodQ& a, const FoodQ& b) { return a.id < b.id; });
  }
  return s;
}

std::vector<uint8_t> encode(const SnapshotHeader& h, const VisibleSet& cur, const VisibleSet* base) {
  std::vector<uint8_t> buf;
  ByteWriter w(buf);
  encode_snapshot(w, h, cur, base);
  return buf;
}

bool decode(const std::vector<uint8_t>& buf, const VisibleSet* base, VisibleSet& out, SnapshotHeader& h) {
  ByteReader r(buf.data(), buf.size());
  return decode_snapshot_header(r, h) && decode_snapshot_body(r, base, out);
}

}  // namespace

TEST(snapshot_codec_roundtrip_full_and_delta) {
  std::mt19937 rng(123);
  int deltas = 0;
  for (int iter = 0; iter < 300; ++iter) {
    // Keep everyone inside one view radius so visibility does not hide changes.
    WorldSnapshot s0 = random_world(rng, 1 + rng() % 40, rng() % 30);
    for (auto& p : s0.players) { p.x = static_cast<uint16_t>(20000 + rng() % 4000); p.y = static_cast<uint16_t>(20000 + rng() % 4000); }
    for (auto& f : s0.food) { f.x = static_cast<uint16_t>(20000 + rng() % 4000); f.y = static_cast<uint16_t>(20000 + rng() % 4000); }
    WorldSnapshot s1 = mutate(s0, rng);
    const uint16_t self = s0.players[rng() % s0.players.size()].id;
    if (std::none_of(s1.players.begin(), s1.players.end(), [&](const PlayerQ& p) { return p.id == self; })) continue;

    const VisibleSet v0 = compute_visible(s0, self);
    const VisibleSet v1 = compute_visible(s1, self);
    SnapshotHeader h{s1.tick, s0.tick, 77};
    VisibleSet out;
    SnapshotHeader hd;

    // Full snapshot (no baseline).
    CHECK(decode(encode(SnapshotHeader{s1.tick, 0, 77}, v1, nullptr), nullptr, out, hd));
    CHECK(out == v1);
    CHECK(hd.last_input_seq == 77 && hd.baseline_tick == 0);

    // Delta against the baseline.
    CHECK(decode(encode(h, v1, &v0), &v0, out, hd));
    CHECK(out == v1);
    ++deltas;
  }
  CHECK(deltas > 200);
}

TEST(snapshot_delta_is_much_smaller_than_full) {
  std::mt19937 rng(5);
  WorldSnapshot s0 = random_world(rng, 60, 40);
  for (auto& p : s0.players) { p.x = static_cast<uint16_t>(20000 + rng() % 4000); p.y = static_cast<uint16_t>(20000 + rng() % 4000); }
  for (auto& f : s0.food) { f.x = static_cast<uint16_t>(20000 + rng() % 4000); f.y = static_cast<uint16_t>(20000 + rng() % 4000); }
  WorldSnapshot s1 = s0;
  s1.tick = 2;
  for (size_t i = 0; i < 10; ++i) s1.players[i].x = static_cast<uint16_t>(s1.players[i].x + 40);
  const uint16_t self = s0.players[0].id;
  const VisibleSet v0 = compute_visible(s0, self), v1 = compute_visible(s1, self);
  const size_t full = encode(SnapshotHeader{2, 0, 0}, v1, nullptr).size();
  const size_t delta = encode(SnapshotHeader{2, 1, 0}, v1, &v0).size();
  CHECK(full > 300);
  CHECK(delta * 5 < full);  // 10 moved players out of 60 -> a small fraction of the full size
}

TEST(snapshot_visibility_radius_and_caps) {
  WorldSnapshot s;
  s.tick = 1;
  const uint16_t center = quantize(1500.0f);
  s.players.push_back(PlayerQ{1, center, center, 400});
  s.players.push_back(PlayerQ{2, quantize(1500.0f + 590.0f), center, 400});  // inside 600
  s.players.push_back(PlayerQ{3, quantize(1500.0f + 610.0f), center, 400});  // outside
  s.players.push_back(PlayerQ{4, quantize(100.0f), quantize(100.0f), 400});  // far
  VisibleSet v = compute_visible(s, 1);
  CHECK(v.players.size() == 2);
  CHECK(v.players[0].id == 1 && v.players[1].id == 2);
  CHECK(compute_visible(s, 999).players.empty());  // unknown self -> empty

  // Cap: 200 neighbours -> at most kMaxVisiblePlayers, self always kept even with the largest id.
  WorldSnapshot crowd;
  crowd.tick = 1;
  for (uint16_t id = 1; id <= 200; ++id) crowd.players.push_back(PlayerQ{id, center, center, 400});
  VisibleSet cv = compute_visible(crowd, 200);
  CHECK(cv.players.size() == kMaxVisiblePlayers);
  CHECK(std::any_of(cv.players.begin(), cv.players.end(), [](const PlayerQ& p) { return p.id == 200; }));
  for (uint16_t id = 1; id <= 100; ++id) crowd.food.push_back(FoodQ{id, center, center});
  CHECK(compute_visible(crowd, 1).food.size() == kMaxVisibleFood);
}

TEST(snapshot_decoder_survives_garbage_and_truncation) {
  std::mt19937 rng(99);
  WorldSnapshot s0 = random_world(rng, 20, 20), s1 = mutate(s0, rng);
  for (auto& p : s0.players) { p.x = 20000; p.y = 20000; }
  for (auto& p : s1.players) { p.x = 20000; p.y = 20000; }
  const uint16_t self = s0.players[0].id;
  const VisibleSet v1 = compute_visible(s1, self);
  const auto good = encode(SnapshotHeader{2, 0, 0}, v1, nullptr);
  VisibleSet out;
  SnapshotHeader h;
  CHECK(decode(good, nullptr, out, h));
  for (size_t n = 0; n < good.size(); ++n) {  // every strict prefix must be rejected
    std::vector<uint8_t> cut(good.begin(), good.begin() + n);
    CHECK(!decode(cut, nullptr, out, h));
  }
  for (int i = 0; i < 3000; ++i) {  // random garbage must never crash (checked under ASan/UBSan)
    std::vector<uint8_t> junk(rng() % 400);
    for (auto& b : junk) b = static_cast<uint8_t>(rng());
    decode(junk, &v1, out, h);
  }
  CHECK(true);
}

TEST(spsc_queue_preserves_order_across_threads) {
  SpscQueue<uint32_t> q(1024);
  constexpr uint32_t N = 200000;
  std::atomic<bool> ordered{true};
  std::thread consumer([&] {
    uint32_t expect = 0, v;
    while (expect < N) {
      if (q.pop(v)) {
        if (v != expect) ordered = false;
        ++expect;
      }
    }
  });
  for (uint32_t i = 0; i < N; ++i) {
    uint32_t v = i;
    while (!q.push(std::move(v))) std::this_thread::yield();
  }
  consumer.join();
  CHECK(ordered.load());
  uint32_t dummy;
  CHECK(!q.pop(dummy));
}

TEST(spsc_outbox_never_loses_control_messages_when_full) {
  SpscQueue<int> q(4);
  Outbox<int> box(q);
  for (int i = 0; i < 10; ++i) box.send(std::move(i));
  CHECK(box.backlog() == 6);
  int dropped_try = 0;
  int x = 99;
  if (!box.try_send(std::move(x))) ++dropped_try;  // droppable messages shed under backlog
  CHECK(dropped_try == 1);
  std::vector<int> got;
  int v;
  for (int round = 0; round < 10; ++round) {
    while (q.pop(v)) got.push_back(v);
    box.flush();
  }
  CHECK(got.size() == 10);
  bool in_order = got.size() == 10;
  for (int i = 0; in_order && i < 10; ++i) in_order = got[static_cast<size_t>(i)] == i;
  CHECK(in_order);
}

TEST(thread_pool_parallel_for_covers_every_index_once) {
  ThreadPool pool(3);
  for (size_t count : {size_t{0}, size_t{1}, size_t{2}, size_t{17}, size_t{1000}}) {
    for (int rep = 0; rep < 200; ++rep) {
      std::vector<std::atomic<int>> hits(count);
      for (auto& h : hits) h = 0;
      pool.parallel_for(count, [&](size_t b, size_t e) {
        for (size_t i = b; i < e; ++i) hits[i].fetch_add(1);
      });
      bool all_once = true;
      for (auto& h : hits) all_once &= (h.load() == 1);
      if (!all_once) {
        CHECK(all_once);
        return;
      }
    }
  }
  CHECK(true);
  ThreadPool inline_pool(0);  // 0 workers = run inline
  int sum = 0;
  inline_pool.parallel_for(10, [&](size_t b, size_t e) { sum += static_cast<int>(e - b); });
  CHECK(sum == 10);
}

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

TEST(sim_input_driven_movement_with_speed_cap) {
  Simulation sim;
  sim.debug_clear_food();
  const uint16_t id = sim.debug_spawn(100, 100, kBaseRadius, 1);
  std::vector<SimOut> out;
  InputCmd cmds[8];
  for (uint32_t i = 0; i < 8; ++i) cmds[i] = cmd(i + 1, 2000, 100);
  sim.on_input(1, cmds, 8, 0);
  sim.tick(out);
  float x, y, r;
  CHECK(sim.debug_player(id, x, y, r));
  // 8 queued inputs, but a single tick applies at most 2 steps (anti-speedhack).
  CHECK_NEAR(x, 100 + 2 * kBaseSpeed, 0.01);
  for (int i = 0; i < 10; ++i) sim.tick(out);
  sim.debug_player(id, x, y, r);
  CHECK_NEAR(x, 100 + 8 * kBaseSpeed, 0.01);  // exactly one step per input, then it stops
  std::vector<ClientView> cv;
  sim.clients(cv);
  CHECK(cv.size() == 1 && cv[0].last_input_seq == 8);
  // Duplicate (redundantly bundled) inputs are applied once.
  sim.on_input(1, cmds, 8, 0);
  sim.tick(out);
  float x2;
  sim.debug_player(id, x2, y, r);
  CHECK_NEAR(x2, x, 0.001);
}

TEST(sim_eating_food_and_players) {
  Simulation sim;
  std::vector<SimOut> out;
  sim.tick(out);
  const FoodQ f = sim.latest().food[0];
  const uint16_t p = sim.debug_spawn(dequantize(f.x), dequantize(f.y), kBaseRadius, 0);
  sim.tick(out);
  float x, y, r;
  sim.debug_player(p, x, y, r);
  CHECK(r >= kBaseRadius + kFoodGrowth);
  CHECK(sim.latest().food.size() == static_cast<size_t>(kFoodCount));  // eaten food respawns

  sim.debug_clear_food();
  const uint16_t big = sim.debug_spawn(1000, 1000, 40, 0);
  const uint16_t small = sim.debug_spawn(1005, 1000, 20, 5);
  const uint16_t peer = sim.debug_spawn(2500, 2500, 20, 6);
  (void)peer;
  out.clear();
  sim.tick(out);
  CHECK(!sim.debug_player(small, x, y, r));  // eaten
  CHECK(sim.debug_player(big, x, y, r));
  CHECK_NEAR(r, 40 + 10, 0.001);  // gains half of the victim's radius
  bool died = false, left = false;
  for (const auto& o : out) {
    if (o.session == 5 && o.type == static_cast<uint8_t>(RelType::Died)) died = true;
    if (o.session == 6 && o.type == static_cast<uint8_t>(RelType::PlayerLeft)) left = true;
  }
  CHECK(died);
  CHECK(left);

  // Similar sizes do not eat each other (needs 15% advantage).
  const uint16_t a = sim.debug_spawn(500, 500, 30, 0), b = sim.debug_spawn(502, 500, 28, 0);
  sim.tick(out);
  CHECK(sim.debug_player(a, x, y, r) && sim.debug_player(b, x, y, r));
}

TEST(sim_join_resume_park_and_expire) {
  SimConfig cfg;
  cfg.grace_ticks = 5;
  Simulation sim(cfg);
  std::vector<SimOut> out;
  sim.on_join(1, "  Bob  ", 0, out);
  uint16_t id = 0;
  uint64_t key = 0;
  for (const auto& o : out) {
    if (o.type == static_cast<uint8_t>(RelType::Joined)) {
      ByteReader r(o.data.data(), o.data.size());
      id = r.u16();
      key = r.u64();
    }
  }
  CHECK(id != 0 && key != 0);
  CHECK(sim.player_count() == 1);

  out.clear();
  sim.on_join(2, "Alice", 0, out);  // second player: both get PlayerInfo about each other
  size_t infos = 0;
  std::string name_seen;
  for (const auto& o : out) {
    if (o.type == static_cast<uint8_t>(RelType::PlayerInfo)) {
      ++infos;
      if (o.session == 2) {
        ByteReader r(o.data.data(), o.data.size());
        r.u16();
        name_seen = r.str8();
      }
    }
  }
  CHECK(infos == 2);
  CHECK(name_seen == "Bob");  // trimmed

  sim.on_leave(1, true, out);  // timeout -> parked, stays in world, no session
  CHECK(sim.player_count() == 2);
  std::vector<ClientView> cv;
  sim.clients(cv);
  CHECK(cv.size() == 1 && cv[0].session == 2);

  out.clear();
  sim.on_join(3, "Bob", key, out);  // resume with the key on a new session
  CHECK(sim.player_count() == 2);
  CHECK(sim.debug_id_of_session(3) == id);
  bool same_id = false;
  for (const auto& o : out) {
    if (o.session == 3 && o.type == static_cast<uint8_t>(RelType::Joined)) {
      ByteReader r(o.data.data(), o.data.size());
      same_id = r.u16() == id;
    }
  }
  CHECK(same_id);

  sim.on_leave(3, true, out);
  for (int i = 0; i < 8; ++i) sim.tick(out);  // grace (5 ticks) exceeded
  CHECK(sim.player_count() == 1);

  out.clear();
  sim.on_leave(2, false, out);  // explicit leave removes at once
  CHECK(sim.player_count() == 0);
}

TEST(integ_client_joins_and_snapshots_match_server_exactly) {
  Server::Config scfg;
  scfg.publish_snapshots = true;
  Server server(scfg);
  CHECK(server.start());

  Client::Config ccfg;
  ccfg.server = Endpoint::loopback(server.port());
  ccfg.name = "tester";
  Client c(ccfg);
  CHECK(c.open());
  const bool ok = minitest::wait_until(
      [&] {
        c.update(Clock::now());
        return c.joined() && c.stats().snapshots_applied > 30;
      },
      6000);
  CHECK(ok);
  CHECK(c.connected());
  CHECK(c.player_id() != 0);
  CHECK(server.connection_count() == 1);
  CHECK(c.stats().malformed == 0);
  CHECK(c.stats().full_snapshots < c.stats().snapshots_applied);  // deltas are in use

  // Bit-exact check: what the client reconstructed equals the server's world
  // filtered by interest management for the same tick.
  const uint32_t tick = c.latest_tick();
  WorldSnapshot truth;
  CHECK(server.snapshot_at(tick, truth));
  CHECK(compute_visible(truth, c.player_id()) == c.latest_visible());
  CHECK(!c.latest_visible().food.empty() || !c.latest_visible().players.empty());
  server.stop();
}

TEST(sim_spawn_protection_and_radius_cap) {
  Simulation sim;
  sim.debug_clear_food();
  std::vector<SimOut> out;
  sim.on_join(1, "fresh", 0, out);  // newly spawned players are protected for kSpawnProtectTicks
  const uint16_t fresh = sim.debug_id_of_session(1);
  sim.debug_set(fresh, 1000, 1000, 20);
  const uint16_t hunter = sim.debug_spawn(1000, 1000, 40, 0);
  (void)hunter;
  float x, y, r;
  for (int i = 0; i < 30; ++i) sim.tick(out);
  CHECK(sim.debug_player(fresh, x, y, r));  // protected: still alive although it is inside a bigger player
  for (int i = 0; i < 40; ++i) sim.tick(out);
  CHECK(!sim.debug_player(fresh, x, y, r));  // protection expired: eaten

  // The radius is capped, so one player cannot grow without bound.
  const uint16_t giant = sim.debug_spawn(2000, 2000, 190, 0);
  sim.debug_spawn(2000, 2000, 100, 0);
  sim.tick(out);
  CHECK(sim.debug_player(giant, x, y, r));
  CHECK_NEAR(r, kMaxRadius, 0.001);
}
