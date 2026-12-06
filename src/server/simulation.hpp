#pragma once
// Authoritative game simulation. Single-threaded and free of any I/O: it is
// driven by on_join/on_leave/on_input calls and tick(), which makes it
// deterministic and unit-testable without sockets.
#include <cstdint>
#include <deque>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "../common/game.hpp"
#include "../common/protocol.hpp"
#include "../common/snapshot.hpp"

namespace sa {

struct InputCmd {
  uint32_t seq = 0;
  uint16_t tx = 0, ty = 0;  // quantized target (mouse position in world units)
  uint32_t view_tick = 0;   // server tick the client was rendering (for lag compensation)
  uint8_t view_frac = 0;    // fraction of a tick, in 1/256
};

struct SimConfig {
  bool lag_compensation = true;
  uint64_t seed = 1;
  uint32_t grace_ticks = 150;  // how long a disconnected player stays in the world (5 s)
};

// Messages the simulation wants the network layer to send.
struct SimOut {
  enum Kind : uint8_t { Reliable, Kick } kind = Reliable;
  uint32_t session = 0;
  uint8_t type = 0;
  std::vector<uint8_t> data;
};

struct ClientView {
  uint32_t session;
  uint16_t player_id;
  uint32_t acked_tick;       // newest snapshot tick the client reports having
  uint32_t last_input_seq;   // last input applied for this player
  uint32_t spawn_tick;       // first snapshot tick containing this player
};

class Simulation {
 public:
  explicit Simulation(const SimConfig& cfg = SimConfig());

  void on_join(uint32_t session, const std::string& name, uint64_t resume_key,
               std::vector<SimOut>& out);
  // park = true: keep the player in the world for grace_ticks (timeout);
  // park = false: remove immediately (explicit leave / disconnect).
  void on_leave(uint32_t session, bool park, std::vector<SimOut>& out);
  void on_input(uint32_t session, const InputCmd* cmds, size_t n, uint32_t ack_tick);

  void tick(std::vector<SimOut>& out);
  void set_lag_compensation(bool on) { cfg_.lag_compensation = on; }

  uint32_t tick_number() const { return tick_; }
  const WorldSnapshot& latest() const { return ring_[tick_ % kSnapshotRing]; }
  const WorldSnapshot* snapshot_at(uint32_t tick) const;
  void clients(std::vector<ClientView>& out) const;
  size_t player_count() const { return players_.size(); }

  // ---- test hooks ----
  uint16_t debug_spawn(float x, float y, float radius, uint32_t session);
  bool debug_player(uint16_t id, float& x, float& y, float& radius) const;
  void debug_set(uint16_t id, float x, float y, float radius);
  void debug_clear_food() { food_.clear(); }
  uint16_t debug_id_of_session(uint32_t session) const;

 private:
  struct Player {
    uint16_t id = 0;
    std::string name;
    float x = 0, y = 0, tx = 0, ty = 0, radius = kBaseRadius;
    uint32_t session = 0;
    uint64_t resume_key = 0;
    uint32_t last_input_seq = 0;
    uint32_t highest_seq = 0;
    std::deque<InputCmd> inputs;
    uint32_t acked_tick = 0;
    uint32_t spawn_tick = 0;
    uint32_t view_tick = 0;
    uint8_t view_frac = 0;
    bool parked = false;
    uint32_t parked_tick = 0;
    uint32_t protected_until = 0;  // spawn protection: cannot be eaten while tick < this
  };
  struct HistPos {
    uint16_t id;
    float x, y;
  };
  struct Hist {
    uint32_t tick = 0;
    std::vector<HistPos> pos;
  };
  static constexpr size_t kHist = 16;

  Player* find(uint16_t id);
  const Player* find(uint16_t id) const;
  Player* find_session(uint32_t session);
  uint16_t alloc_player_id();
  uint16_t alloc_food_id();
  void spawn_food();
  void remove_player(uint16_t id, std::vector<SimOut>& out);
  void broadcast_left(uint16_t id, std::vector<SimOut>& out);
  void send_info(uint32_t to_session, const Player& p, std::vector<SimOut>& out);
  double view_time(const Player& eater) const;
  void rewound_pos(uint16_t id, double view, float& x, float& y) const;
  void resolve_collisions(std::vector<SimOut>& out);

  SimConfig cfg_;
  std::mt19937_64 rng_;
  uint32_t tick_ = 0;
  uint16_t next_player_id_ = 1;
  uint16_t next_food_id_ = 1;
  std::vector<Player> players_;  // sorted by id
  std::vector<FoodQ> food_;      // sorted by id
  std::unordered_map<uint32_t, uint16_t> by_session_;
  std::vector<WorldSnapshot> ring_;
  Hist hist_[kHist];
};

}  // namespace sa
