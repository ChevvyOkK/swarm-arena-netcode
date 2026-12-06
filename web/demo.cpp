// WebAssembly host for the in-browser demo. It contains no game or network
// logic of its own: it wires the *same* sa_core code that the native server,
// tests and benchmarks use (Simulation, snapshot codec, Connection, handshake,
// Client with Predictor/Interpolator, Conditioner) to an in-memory network and
// exposes a flat float frame for the canvas renderer in index.html.
#include <emscripten/emscripten.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "client/bot.hpp"
#include "net/memnet.hpp"
#include "server/server.hpp"

namespace {

using Clock = sa::Client::Clock;

constexpr uint16_t kServerPort = 7777;
constexpr int kMaxBots = 150;
constexpr size_t kHeader = 24;

struct Demo {
  sa::MemNet net;
  std::unique_ptr<sa::Server> server;
  std::unique_ptr<sa::Client> player;
  std::vector<std::unique_ptr<sa::Bot>> bots;
  struct Leaving {
    std::unique_ptr<sa::Bot> bot;
    Clock::time_point until;
  };
  std::vector<Leaving> leaving;  // disconnected bots kept alive until their Disconnect is flushed
  sa::ConditionerConfig cond;
  uint64_t next_seed = 100;
  std::vector<float> frame;
};

Demo* g = nullptr;

sa::Client::Config client_config(const char* name) {
  sa::Client::Config c;
  c.server = sa::Endpoint::loopback(kServerPort);
  c.name = name;
  c.conditioner = g->cond;
  c.memnet = &g->net;
  c.seed = g->next_seed++;
  c.conditioner.seed = c.seed;
  return c;
}

}  // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE int demo_init() {
  delete g;
  g = new Demo();
  sa::Server::Config sc;
  sc.port = kServerPort;
  sc.memnet = &g->net;
  g->server = std::make_unique<sa::Server>(sc);
  if (!g->server->start()) return 0;
  g->player = std::make_unique<sa::Client>(client_config("you"));
  if (!g->player->open()) return 0;
  return 1;
}

EMSCRIPTEN_KEEPALIVE void demo_set_conditioner(float loss, int latency_ms, int jitter_ms) {
  g->cond.loss = loss;
  g->cond.latency_ms = latency_ms;
  g->cond.jitter_ms = jitter_ms;
  g->player->set_conditioner(g->cond);
  for (auto& b : g->bots) b->client().set_conditioner(g->cond);
}

EMSCRIPTEN_KEEPALIVE void demo_set_lag_compensation(int on) { g->server->set_lag_compensation(on != 0); }

EMSCRIPTEN_KEEPALIVE void demo_set_target(float x, float y) { g->player->set_target(x, y); }

EMSCRIPTEN_KEEPALIVE void demo_set_bots(int n) {
  n = std::max(0, std::min(n, kMaxBots));
  while (static_cast<int>(g->bots.size()) < n) {
    auto b = std::make_unique<sa::Bot>(client_config("bot"), g->next_seed++);
    if (!b->open()) break;
    g->bots.push_back(std::move(b));
  }
  while (static_cast<int>(g->bots.size()) > n) {
    auto b = std::move(g->bots.back());
    g->bots.pop_back();
    b->client().disconnect();
    const auto grace = std::chrono::milliseconds(2 * g->cond.latency_ms + g->cond.jitter_ms + 300);
    g->leaving.push_back({std::move(b), Clock::now() + grace});
  }
}

// Advances everything to the current time and rebuilds the frame buffer.
EMSCRIPTEN_KEEPALIVE const float* demo_step() {
  const auto now = Clock::now();
  g->server->pump();
  g->player->update(now);
  for (auto& b : g->bots) b->update(now);
  for (auto& l : g->leaving) l.bot->update(now);
  g->leaving.erase(std::remove_if(g->leaving.begin(), g->leaving.end(),
                                  [&](const Demo::Leaving& l) { return now >= l.until; }),
                   g->leaving.end());

  const sa::Client& c = *g->player;
  const sa::WorldSnapshot& w = g->server->simulation().latest();
  std::vector<float>& f = g->frame;
  f.assign(kHeader, 0.0f);

  const bool ready = c.joined() && c.predicted().valid;
  f[0] = static_cast<float>(g->server->current_tick());
  f[1] = c.player_id();
  f[2] = ready ? 1.0f : 0.0f;
  f[3] = c.predicted().x;
  f[4] = c.predicted().y;
  f[5] = c.predicted().radius;
  for (const sa::PlayerQ& p : c.latest_visible().players) {
    if (p.id == c.player_id()) {
      f[6] = sa::dequantize(p.x);
      f[7] = sa::dequantize(p.y);
      f[8] = 1.0f;
    }
  }
  f[9] = static_cast<float>(c.rtt_ms());
  f[10] = static_cast<float>(c.transport().dropped_by_conditioner());
  f[11] = static_cast<float>(c.transport().submitted_to_conditioner());
  f[12] = static_cast<float>(c.stats().reconciliations);
  f[13] = static_cast<float>(c.stats().sum_error);
  f[14] = static_cast<float>(c.stats().max_error);
  f[15] = g->server->last_tick_us();
  f[16] = static_cast<float>(g->server->connection_count());
  f[17] = static_cast<float>(c.stats().snapshots_applied);
  f[18] = static_cast<float>(c.transport().bytes_received());
  f[19] = static_cast<float>(c.stats().deaths);
  f[20] = static_cast<float>(c.render_tick());
  f[21] = static_cast<float>(c.latest_tick());

  f.push_back(static_cast<float>(w.players.size()));
  for (const sa::PlayerQ& p : w.players) {
    f.push_back(p.id);
    f.push_back(sa::dequantize(p.x));
    f.push_back(sa::dequantize(p.y));
    f.push_back(sa::dequantize(p.r));
  }
  f.push_back(static_cast<float>(w.food.size()));
  for (const sa::FoodQ& fd : w.food) {
    f.push_back(sa::dequantize(fd.x));
    f.push_back(sa::dequantize(fd.y));
  }
  // What the player's client knows about other players: the raw latest snapshot
  // position and the interpolated (100 ms in the past) position.
  size_t count_at = f.size();
  f.push_back(0.0f);
  float n_remote = 0;
  for (const sa::PlayerQ& p : c.latest_visible().players) {
    if (p.id == c.player_id()) continue;
    float ix = sa::dequantize(p.x), iy = sa::dequantize(p.y);
    c.interpolated(p.id, ix, iy);
    f.push_back(p.id);
    f.push_back(sa::dequantize(p.x));
    f.push_back(sa::dequantize(p.y));
    f.push_back(ix);
    f.push_back(iy);
    f.push_back(sa::dequantize(p.r));
    n_remote += 1;
  }
  f[count_at] = n_remote;
  return f.data();
}

EMSCRIPTEN_KEEPALIVE int demo_frame_len() { return static_cast<int>(g->frame.size()); }

}  // extern "C"
