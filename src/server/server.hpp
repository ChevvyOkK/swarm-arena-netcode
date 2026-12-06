#pragma once
// Authoritative server: two threads.
//   * I/O thread: socket, handshake, connection layer (acks, reliable
//     channel), packet parsing/framing. Never touches game state.
//   * Simulation thread: fixed 30 Hz tick, owns the Simulation, builds and
//     serializes per-client snapshots (optionally on a thread pool).
// They communicate only through two lock-free SPSC queues (ADR 0001).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../common/protocol.hpp"
#include "../net/connection.hpp"
#include "../net/transport.hpp"
#include "simulation.hpp"
#include "spsc_queue.hpp"
#include "thread_pool.hpp"

namespace sa {

// I/O thread -> simulation thread.
struct SimEvent {
  enum Kind : uint8_t { Join, Leave, Input } kind = Input;
  uint32_t session = 0;
  bool park = false;           // Leave
  std::string name;            // Join
  uint64_t resume_key = 0;     // Join
  uint32_t ack_tick = 0;       // Input
  uint8_t n_inputs = 0;        // Input
  InputCmd inputs[kMaxInputsPerPacket];
};

// Simulation thread -> I/O thread.
struct OutMsg {
  enum Kind : uint8_t { Reliable, Snapshot, Kick } kind = Reliable;
  uint32_t session = 0;
  uint8_t rel_type = 0;
  std::vector<uint8_t> data;
};

class Server {
 public:
  using Clock = std::chrono::steady_clock;

  struct Config {
    uint16_t port = 0;  // 0 = ephemeral (tests)
    ConditionerConfig conditioner;
    int timeout_ms = 3000;
    uint32_t grace_ms = 5000;
    size_t max_clients = 1024;
    bool lag_compensation = true;
    size_t serialize_threads = 0;   // 0 = serialize snapshots on the simulation thread
    bool publish_snapshots = false; // keep a copy of recent snapshots for tests/tools
    // Single-threaded hosts (WebAssembly demo): serve from an in-memory network and
    // run both loops from the caller via pump() instead of starting threads.
    MemNet* memnet = nullptr;
    uint64_t seed = 1;
  };

  explicit Server(const Config& cfg);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  bool start();
  void stop();
  // Manual mode (Config::memnet set): runs one I/O pass and every simulation
  // tick that is due, on the calling thread.
  void pump();
  // Manual mode only (no other thread may be running the server).
  const Simulation& simulation() const { return sim_; }
  void set_lag_compensation(bool on) { sim_.set_lag_compensation(on); }
  float last_tick_us() const { return last_tick_us_.load(); }
  uint16_t port() const { return transport_.local_port(); }

  size_t connection_count() const { return conn_count_.load(); }
  uint64_t bytes_sent() const { return transport_.bytes_sent(); }
  uint64_t bytes_received() const { return transport_.bytes_received(); }
  uint64_t packets_received() const { return transport_.packets_received(); }
  uint64_t packets_sent() const { return transport_.packets_sent(); }
  uint32_t current_tick() const { return tick_.load(); }
  uint64_t dropped_inputs() const { return dropped_inputs_.load(); }

  // Per-tick time (simulation + snapshot serialization), microseconds.
  // Only read after stop().
  const std::vector<float>& tick_times_us() const { return tick_us_; }
  size_t ticks_recorded() const { return ticks_recorded_.load(); }

  // Copy of a recent published snapshot (requires publish_snapshots).
  bool snapshot_at(uint32_t tick, WorldSnapshot& out) const;

 private:
  struct Peer {
    Connection conn;
    uint64_t nonce;
  };

  void io_loop();
  void sim_loop();
  void io_step(Clock::time_point& next_service);
  void sim_step();
  void handle_datagram(const std::vector<uint8_t>& buf, const Endpoint& from, Clock::time_point now);
  void handle_data(Peer& peer, ByteReader& r, Clock::time_point now);
  void drain_out(Clock::time_point now);
  void service(Clock::time_point now);
  void drop_connection(uint32_t session, bool park);
  uint64_t bucket(Clock::time_point now) const;
  uint64_t token_for(const Endpoint& ep, uint64_t nonce, uint64_t bucket) const;
  void build_snapshot(const ClientView& c, const WorldSnapshot& cur, OutMsg& m) const;

  Config cfg_;
  Transport transport_;
  SecretKey secret_;
  Clock::time_point epoch_;

  // I/O-thread state.
  std::unordered_map<uint32_t, Peer> peers_;
  std::unordered_map<Endpoint, uint32_t, EndpointHash> by_addr_;

  // Cross-thread plumbing.
  SpscQueue<SimEvent> in_q_;
  SpscQueue<OutMsg> out_q_;
  Outbox<SimEvent> in_box_;  // producer: I/O thread
  Outbox<OutMsg> out_box_;   // producer: simulation thread

  // Simulation-thread state.
  Simulation sim_;
  ThreadPool pool_;
  std::vector<float> tick_us_;
  std::vector<SimOut> sim_outs_;
  std::vector<ClientView> sim_clients_;
  std::vector<OutMsg> sim_msgs_;
  std::vector<uint8_t> io_buf_;
  Clock::time_point io_next_service_, sim_next_tick_;
  bool manual_started_ = false;
  std::atomic<float> last_tick_us_{0.0f};

  std::atomic<size_t> conn_count_{0};
  std::atomic<uint32_t> tick_{0};
  std::atomic<uint64_t> dropped_inputs_{0};
  std::atomic<size_t> ticks_recorded_{0};
  std::atomic<bool> running_{false};
  std::thread io_thread_, sim_thread_;

  mutable std::mutex pub_m_;
  std::deque<WorldSnapshot> published_;
};

}  // namespace sa
