#include "simulation.hpp"

#include <algorithm>
#include <cmath>

namespace sa {

namespace {

std::string sanitize_name(const std::string& raw) {
  size_t b = 0, e = raw.size();
  while (b < e && (raw[b] == ' ' || raw[b] == '\t')) ++b;
  while (e > b && (raw[e - 1] == ' ' || raw[e - 1] == '\t')) --e;
  std::string s = raw.substr(b, std::min<size_t>(e - b, 16));
  for (char& c : s) {
    if (static_cast<unsigned char>(c) < 0x20) c = '?';
  }
  return s.empty() ? std::string("Anon") : s;
}

std::vector<uint8_t> joined_payload(uint16_t id, uint64_t key) {
  std::vector<uint8_t> d;
  ByteWriter w(d);
  w.u16(id);
  w.u64(key);
  return d;
}

float dist2(float ax, float ay, float bx, float by) {
  const float dx = ax - bx, dy = ay - by;
  return dx * dx + dy * dy;
}

}  // namespace

Simulation::Simulation(const SimConfig& cfg) : cfg_(cfg), rng_(cfg.seed), ring_(kSnapshotRing) {
  for (int i = 0; i < kFoodCount; ++i) spawn_food();
}

Simulation::Player* Simulation::find(uint16_t id) {
  auto it = std::lower_bound(players_.begin(), players_.end(), id,
                             [](const Player& p, uint16_t k) { return p.id < k; });
  return (it != players_.end() && it->id == id) ? &*it : nullptr;
}

const Simulation::Player* Simulation::find(uint16_t id) const {
  return const_cast<Simulation*>(this)->find(id);
}

Simulation::Player* Simulation::find_session(uint32_t session) {
  auto it = by_session_.find(session);
  return it == by_session_.end() ? nullptr : find(it->second);
}

uint16_t Simulation::alloc_player_id() {
  for (;;) {
    if (next_player_id_ == 0) next_player_id_ = 1;
    const uint16_t id = next_player_id_++;
    if (!find(id)) return id;
  }
}

uint16_t Simulation::alloc_food_id() {
  for (;;) {
    if (next_food_id_ == 0) next_food_id_ = 1;
    const uint16_t id = next_food_id_++;
    auto it = std::lower_bound(food_.begin(), food_.end(), id,
                               [](const FoodQ& f, uint16_t k) { return f.id < k; });
    if (it == food_.end() || it->id != id) return id;
  }
}

void Simulation::spawn_food() {
  std::uniform_real_distribution<float> d(0.0f, kWorldSize);
  FoodQ f;
  f.id = alloc_food_id();
  f.x = quantize(d(rng_));
  f.y = quantize(d(rng_));
  auto it = std::lower_bound(food_.begin(), food_.end(), f.id,
                             [](const FoodQ& a, uint16_t k) { return a.id < k; });
  food_.insert(it, f);
}

void Simulation::send_info(uint32_t to_session, const Player& p, std::vector<SimOut>& out) {
  SimOut o;
  o.kind = SimOut::Reliable;
  o.session = to_session;
  o.type = static_cast<uint8_t>(RelType::PlayerInfo);
  ByteWriter w(o.data);
  w.u16(p.id);
  w.str8(p.name);
  out.push_back(std::move(o));
}

void Simulation::broadcast_left(uint16_t id, std::vector<SimOut>& out) {
  for (const Player& q : players_) {
    if (q.session == 0 || q.id == id) continue;
    SimOut o;
    o.session = q.session;
    o.type = static_cast<uint8_t>(RelType::PlayerLeft);
    ByteWriter w(o.data);
    w.u16(id);
    out.push_back(std::move(o));
  }
}

void Simulation::remove_player(uint16_t id, std::vector<SimOut>& out) {
  auto it = std::lower_bound(players_.begin(), players_.end(), id,
                             [](const Player& p, uint16_t k) { return p.id < k; });
  if (it == players_.end() || it->id != id) return;
  if (it->session != 0) by_session_.erase(it->session);
  players_.erase(it);
  broadcast_left(id, out);
}

void Simulation::on_join(uint32_t session, const std::string& name, uint64_t resume_key,
                         std::vector<SimOut>& out) {
  uint16_t id = 0;
  if (Player* existing = find_session(session)) {
    id = existing->id;  // duplicate join on the same session: just confirm again
  } else {
    Player* p = nullptr;
    if (resume_key != 0) {
      for (Player& q : players_) {
        if (q.resume_key == resume_key) {
          p = &q;
          break;
        }
      }
    }
    if (p) {
      if (p->session != 0 && p->session != session) {
        SimOut k;
        k.kind = SimOut::Kick;
        k.session = p->session;
        out.push_back(std::move(k));
        by_session_.erase(p->session);
      }
      p->session = session;
      p->parked = false;
      p->acked_tick = 0;  // client has no baseline after reconnecting
      p->inputs.clear();
      by_session_[session] = p->id;
      id = p->id;
    } else {
      Player np;
      np.id = alloc_player_id();
      np.name = sanitize_name(name);
      std::uniform_real_distribution<float> d(0.0f, kWorldSize);
      np.x = dequantize(quantize(d(rng_)));
      np.y = dequantize(quantize(d(rng_)));
      np.tx = np.x;
      np.ty = np.y;
      np.session = session;
      np.resume_key = rng_() | 1u;
      np.spawn_tick = tick_ + 1;
      np.protected_until = tick_ + kSpawnProtectTicks;
      id = np.id;
      auto it = std::lower_bound(players_.begin(), players_.end(), id,
                                 [](const Player& a, uint16_t k) { return a.id < k; });
      players_.insert(it, std::move(np));
      by_session_[session] = id;
    }
  }

  const Player* me = find(id);
  SimOut j;
  j.session = session;
  j.type = static_cast<uint8_t>(RelType::Joined);
  j.data = joined_payload(me->id, me->resume_key);
  out.push_back(std::move(j));
  for (const Player& q : players_) {
    if (q.id != me->id) send_info(session, q, out);
    if (q.session != 0 && q.id != me->id) send_info(q.session, *me, out);
  }
}

void Simulation::on_leave(uint32_t session, bool park, std::vector<SimOut>& out) {
  Player* p = find_session(session);
  if (!p) return;
  if (park) {
    by_session_.erase(session);
    p->session = 0;
    p->parked = true;
    p->parked_tick = tick_;
    p->inputs.clear();
  } else {
    remove_player(p->id, out);
  }
}

void Simulation::on_input(uint32_t session, const InputCmd* cmds, size_t n, uint32_t ack_tick) {
  Player* p = find_session(session);
  if (!p) return;
  p->acked_tick = ack_tick;
  for (size_t i = 0; i < n; ++i) {
    if (cmds[i].seq <= p->highest_seq) continue;  // duplicate from redundant bundling
    p->highest_seq = cmds[i].seq;
    p->inputs.push_back(cmds[i]);
    if (p->inputs.size() > 32) p->inputs.pop_front();
  }
}

const WorldSnapshot* Simulation::snapshot_at(uint32_t tick) const {
  if (tick == 0) return nullptr;
  const WorldSnapshot& s = ring_[tick % kSnapshotRing];
  return s.tick == tick ? &s : nullptr;
}

void Simulation::clients(std::vector<ClientView>& out) const {
  out.clear();
  for (const Player& p : players_) {
    if (p.session != 0) {
      out.push_back(ClientView{p.session, p.id, p.acked_tick, p.last_input_seq, p.spawn_tick});
    }
  }
}

double Simulation::view_time(const Player& e) const {
  if (!cfg_.lag_compensation || e.view_tick == 0) return tick_;
  double v = e.view_tick + e.view_frac / 256.0;
  const double lo = tick_ > kMaxRewindTicks ? tick_ - static_cast<double>(kMaxRewindTicks) : 0.0;
  v = std::max(v, lo);
  v = std::min(v, static_cast<double>(tick_));
  return v;
}

void Simulation::rewound_pos(uint16_t id, double view, float& x, float& y) const {
  const uint32_t t0 = static_cast<uint32_t>(std::floor(view));
  const float frac = static_cast<float>(view - t0);
  const Hist& h0 = hist_[t0 % kHist];
  if (h0.tick != t0) return;  // too old / not recorded: use current position
  auto find_pos = [&](const Hist& h) -> const HistPos* {
    auto it = std::lower_bound(h.pos.begin(), h.pos.end(), id,
                               [](const HistPos& p, uint16_t k) { return p.id < k; });
    return (it != h.pos.end() && it->id == id) ? &*it : nullptr;
  };
  const HistPos* a = find_pos(h0);
  if (!a) return;  // victim did not exist back then
  float rx = a->x, ry = a->y;
  const Hist& h1 = hist_[(t0 + 1) % kHist];
  if (frac > 0.0f && h1.tick == t0 + 1) {
    if (const HistPos* b = find_pos(h1)) {
      rx = a->x + (b->x - a->x) * frac;
      ry = a->y + (b->y - a->y) * frac;
    }
  }
  x = rx;
  y = ry;
}

void Simulation::resolve_collisions(std::vector<SimOut>& out) {
  const size_t n = players_.size();
  std::vector<int> eaten_by(n, -1);
  for (size_t b = 0; b < n; ++b) {
    const Player& e = players_[b];
    const double view = view_time(e);
    const bool rewind = cfg_.lag_compensation && e.session != 0 && view < tick_;
    for (size_t a = 0; a < n; ++a) {
      if (a == b || eaten_by[a] >= 0) continue;
      const Player& v = players_[a];
      if (tick_ < v.protected_until) continue;
      if (e.radius < v.radius * kEatSizeRatio) continue;
      float vx = v.x, vy = v.y;
      if (rewind) rewound_pos(v.id, view, vx, vy);
      // Victim's centre must be inside the eater's circle.
      if (dist2(vx, vy, e.x, e.y) < e.radius * e.radius) eaten_by[a] = static_cast<int>(b);
    }
  }

  std::vector<float> gain(n, 0.0f);
  std::vector<uint16_t> victims;
  for (size_t a = 0; a < n; ++a) {
    if (eaten_by[a] < 0) continue;
    gain[static_cast<size_t>(eaten_by[a])] += players_[a].radius * kEatGainFactor;
    victims.push_back(players_[a].id);
    const Player& v = players_[a];
    if (v.session != 0) {
      SimOut o;
      o.session = v.session;
      o.type = static_cast<uint8_t>(RelType::Died);
      ByteWriter w(o.data);
      w.u16(players_[static_cast<size_t>(eaten_by[a])].id);
      out.push_back(std::move(o));
    }
  }
  for (size_t i = 0; i < n; ++i) players_[i].radius = std::min(players_[i].radius + gain[i], kMaxRadius);
  for (uint16_t id : victims) remove_player(id, out);
}

void Simulation::tick(std::vector<SimOut>& out) {
  ++tick_;

  // 1. Consume inputs: one simulation step per input (two when the queue has
  //    backed up, which caps a client's effective speed at ~2 steps/tick).
  for (Player& p : players_) {
    const size_t n = p.inputs.size();
    size_t steps = n > 3 ? 2 : (n > 0 ? 1 : 0);
    while (steps-- > 0 && !p.inputs.empty()) {
      const InputCmd c = p.inputs.front();
      p.inputs.pop_front();
      p.tx = dequantize(c.tx);
      p.ty = dequantize(c.ty);
      step_move(p.x, p.y, p.tx, p.ty, p.radius);
      p.last_input_seq = c.seq;
      p.view_tick = c.view_tick;
      p.view_frac = c.view_frac;
    }
  }

  // 2. Food.
  std::vector<uint16_t> eaten;
  for (const FoodQ& f : food_) {
    const float fx = dequantize(f.x), fy = dequantize(f.y);
    for (Player& p : players_) {
      if (p.parked) continue;
      const float r = p.radius + kFoodRadius;
      if (dist2(p.x, p.y, fx, fy) < r * r) {
        p.radius = std::min(p.radius + kFoodGrowth, kMaxRadius);
        eaten.push_back(f.id);
        break;
      }
    }
  }
  for (uint16_t id : eaten) {
    food_.erase(std::remove_if(food_.begin(), food_.end(), [&](const FoodQ& f) { return f.id == id; }),
                food_.end());
    spawn_food();
  }

  // 3. Record positions for lag compensation (before collisions).
  Hist& h = hist_[tick_ % kHist];
  h.tick = tick_;
  h.pos.clear();
  for (const Player& p : players_) h.pos.push_back(HistPos{p.id, p.x, p.y});

  // 4. Player-vs-player eating (with rewind for the eater's view).
  resolve_collisions(out);

  // 5. Expire parked (disconnected) players.
  std::vector<uint16_t> expired;
  for (const Player& p : players_) {
    if (p.parked && tick_ - p.parked_tick > cfg_.grace_ticks) expired.push_back(p.id);
  }
  for (uint16_t id : expired) remove_player(id, out);

  // 6. Publish the snapshot for this tick.
  WorldSnapshot& s = ring_[tick_ % kSnapshotRing];
  s.tick = tick_;
  s.players.clear();
  for (const Player& p : players_) {
    s.players.push_back(PlayerQ{p.id, quantize(p.x), quantize(p.y), quantize(p.radius)});
  }
  s.food = food_;
}

uint16_t Simulation::debug_spawn(float x, float y, float radius, uint32_t session) {
  Player p;
  p.id = alloc_player_id();
  p.name = "dbg";
  p.x = p.tx = x;
  p.y = p.ty = y;
  p.radius = radius;
  p.session = session;
  p.resume_key = rng_() | 1u;
  p.spawn_tick = tick_ + 1;
  const uint16_t id = p.id;
  auto it = std::lower_bound(players_.begin(), players_.end(), id,
                             [](const Player& a, uint16_t k) { return a.id < k; });
  players_.insert(it, std::move(p));
  if (session != 0) by_session_[session] = id;
  return id;
}

bool Simulation::debug_player(uint16_t id, float& x, float& y, float& radius) const {
  const Player* p = find(id);
  if (!p) return false;
  x = p->x;
  y = p->y;
  radius = p->radius;
  return true;
}

void Simulation::debug_set(uint16_t id, float x, float y, float radius) {
  if (Player* p = find(id)) {
    p->x = p->tx = x;
    p->y = p->ty = y;
    p->radius = radius;
  }
}

uint16_t Simulation::debug_id_of_session(uint32_t session) const {
  auto it = by_session_.find(session);
  return it == by_session_.end() ? 0 : it->second;
}

}  // namespace sa
