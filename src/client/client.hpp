#pragma once
// Headless game client: handshake, reliable join, input sending at 30 Hz,
// snapshot decoding, client-side prediction with reconciliation, entity
// interpolation and automatic reconnection. Driven by calling update(now).
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <random>
#include <string>

#include "../common/snapshot.hpp"
#include "../net/connection.hpp"
#include "../net/transport.hpp"
#include "interpolator.hpp"
#include "predictor.hpp"

namespace sa {

class Client {
 public:
  using Clock = std::chrono::steady_clock;

  struct Config {
    Endpoint server;
    std::string name = "bot";
    ConditionerConfig conditioner;
    int timeout_ms = 2000;
    uint64_t seed = 1;
    MemNet* memnet = nullptr;  // in-memory network instead of a UDP socket (WebAssembly demo)
  };

  enum class State { Disconnected, Requesting, Challenged, Connected };

  struct Stats {
    uint64_t snapshots_applied = 0;
    uint64_t full_snapshots = 0;
    uint64_t no_baseline = 0;
    uint64_t malformed = 0;
    uint64_t reconciliations = 0;
    double max_error = 0.0;   // largest correction applied by reconciliation
    double sum_error = 0.0;
    uint64_t deaths = 0;
    uint64_t reconnects = 0;
  };

  explicit Client(const Config& cfg);

  bool open() { return cfg_.memnet ? transport_.open_mem(*cfg_.memnet, 0) : transport_.open(0); }
  void set_conditioner(const ConditionerConfig& c) { transport_.set_conditioner(c); }
  void update(Clock::time_point now);
  void disconnect();

  // Desired target in world units (the "mouse"); sampled once per client tick.
  void set_target(float x, float y) {
    target_x_ = x;
    target_y_ = y;
  }
  // Test hook: drop all traffic in both directions (simulates an outage).
  void set_blackhole(bool on) { blackhole_ = on; }

  State state() const { return state_; }
  bool connected() const { return state_ == State::Connected; }
  bool joined() const { return joined_; }
  uint16_t player_id() const { return player_id_; }
  const Predictor::State& predicted() const { return pred_.state(); }
  uint32_t latest_tick() const { return latest_tick_; }
  const VisibleSet& latest_visible() const { return latest_vis_; }
  const Stats& stats() const { return stats_; }
  double rtt_ms() const { return conn_ ? conn_->rtt_ms() : 0.0; }
  double render_tick() const { return render_tick_; }
  // Interpolated (100 ms in the past) position of another player.
  bool interpolated(uint16_t id, float& x, float& y) const {
    return interp_.sample(id, render_tick_, x, y);
  }
  const Transport& transport() const { return transport_; }
  size_t known_names() const { return names_.size(); }
  size_t reliable_in_flight() const { return conn_ ? conn_->reliable_in_flight() : 0; }

 private:
  void handle(const std::vector<uint8_t>& buf, Clock::time_point now);
  void handle_reliable(const Connection::Incoming& m);
  void handle_snapshot(ByteReader& r);
  void tick(Clock::time_point now);
  void send_packet(bool with_input, Clock::time_point now);
  void send_raw(const std::vector<uint8_t>& p);
  void queue_join();
  void go_disconnected(Clock::time_point now, int retry_ms);

  Config cfg_;
  Transport transport_;
  std::mt19937_64 rng_;
  State state_ = State::Disconnected;
  uint64_t nonce_ = 0;
  uint64_t token_ = 0;
  std::unique_ptr<Connection> conn_;
  Clock::time_point next_attempt_, next_resend_, hs_start_, next_tick_, last_update_;
  bool started_ = false;
  bool blackhole_ = false;

  // Game state.
  bool joined_ = false;
  uint16_t player_id_ = 0;
  uint64_t resume_key_ = 0;
  std::map<uint16_t, std::string> names_;
  float target_x_ = 0, target_y_ = 0;
  uint32_t input_seq_ = 0;
  uint32_t acked_tick_ = 0;
  uint32_t latest_tick_ = 0;
  VisibleSet latest_vis_;
  struct Hist {
    uint32_t tick = 0;
    VisibleSet vis;
  };
  std::vector<Hist> history_;
  Predictor pred_;
  Interpolator interp_;
  double render_tick_ = 0.0;
  bool render_init_ = false;
  Stats stats_;
};

}  // namespace sa
