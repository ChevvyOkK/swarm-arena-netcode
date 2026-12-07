English · [Русский](README.ru.md)

# swarm-arena-netcode

[![CI](https://github.com/ChevvyOkK/swarm-arena-netcode/actions/workflows/ci.yml/badge.svg)](https://github.com/ChevvyOkK/swarm-arena-netcode/actions/workflows/ci.yml)

[![Live demo: the C++ server and client compiled to WebAssembly; packet loss raised to 20% and latency to 150 ms, client-side prediction switched off and on.](docs/media/demo.webp)](docs/media/demo.mp4)

*Live demo: the C++ server and client compiled to WebAssembly; packet loss raised to 20% and latency to 150 ms, client-side prediction switched off and on.*


An authoritative game server in **C++20** over **UDP**: a custom binary protocol with packet numbers and acknowledgements, a reliable channel for join/leave, delta snapshots with interest management, a 30 Hz tick, a headless client with **client-side prediction + server reconciliation**, interpolation (100 ms buffer) and **lag compensation**, a network simulator (loss, delay, jitter) and integration tests that run the server and bots at 0%, 5% and 20% packet loss.

This is the second generation of the [swarm-arena](https://github.com/ChevvyOkK/swarm-arena-server) project: the game rules (an agar.io-like world: food, growth, eating smaller players, a big player is slower) come from the Rust/WebSocket version, and the network layer is written anew. Instead of TCP/WebSocket with JSON at 20 Hz, this version uses UDP, a binary format and 30 Hz.

**Status:** M1-M4 are done, CI is green (Linux gcc, Linux clang, Windows MSVC, ASan+UBSan, TSan, benchmarks). Not done: a WebSocket-to-UDP bridge for the old JS client (it was optional in the spec).

The documents under `docs/` (protocol, ADRs, reviews, interview notes) are written in Russian.

## Contents

- [What is here](#what-is-here)
- [Live demo](#live-demo)
- [Architecture](#architecture)
- [How it works](#how-it-works)
- [Benchmarks](#benchmarks)
- [Tests and CI](#tests-and-ci)
- [Build and run](#build-and-run)
- [Engineering Decisions](#engineering-decisions)
- [Known Limitations](#known-limitations)
- [Repository layout](#repository-layout)

## What is here

### Network run visualization

After building, `swarm_trace clean.csv clean` and `swarm_trace impaired.csv impaired` record two
15-second runs through a real UDP socket on loopback. Open
[`tools/trace-viewer.html`](tools/trace-viewer.html) in a browser and load the CSV. The slider shows the
client's predicted position and the last position received from the server. The page works locally.

In `clean` the conditioner is off. In `impaired`, both directions of the client have 20% loss probability,
80 ms of base one-way delay and up to 20 ms of jitter. The gap between the two trajectories includes
the observation delay. The maximum correction comes from reconciliation. These traces show the behavior of
a single bot. The `server_tick_us` column holds the processing time of the server tick whose snapshot is visible in that
row. The wait for the next tick is not included. To measure server performance
under load, use the separate `swarm_bench`.

### Decoder fuzzing

Clang with libFuzzer, ASan and UBSan checks the outer header, the reliable message section and full
snapshots and deltas. The seed corpus is created by the protocol serializers. The fuzzer checks that a repeat of
an accepted packet does not deliver the message a second time, and that a decoded snapshot contains unique
sorted identifiers. No UDP sockets are opened in this test.

```bash
cmake -S . -B fuzz-build -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSA_FUZZ_PACKETS=ON
cmake --build fuzz-build --target swarm_fuzz_seeds swarm_packet_fuzz --parallel
./fuzz-build/swarm_fuzz_seeds fuzz-results/corpus
./fuzz-build/swarm_packet_fuzz -seed=4529 -max_len=1472 -timeout=5 -runs=20000 -artifact_prefix=fuzz-results/ fuzz-results/corpus
```

On Windows x64, point to `clang++.exe` from LLVM-MinGW, add its `bin` to `PATH` and run
the files with the `.exe` extension. Network integration and multithreading are checked by separate tests.

| Area             | What is done                                                                                                                                                                                                                  |
| ---------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Transport        | UDP sockets (POSIX and Winsock) behind a thin wrapper, `Transport` with a conditioner in both directions                                                                                                                      |
| Protocol         | custom binary format: `seq/ack/ack_bits`, RTT and loss accounting, deduplication, a **reliable ordered channel** (join/leave/death), **unreliable** snapshots and inputs. Specification: [docs/protocol.md](docs/protocol.md) (in Russian) |
| Connection       | handshake with a **challenge token** (SipHash-2-4, stateless until confirmed, protection against amplification), keepalive, timeouts, entity **resume** by `resume_key`                                                       |
| Server           | authoritative simulation, fixed 30 Hz tick, an I/O thread and a simulation thread connected by **lock-free SPSC queues**, an optional thread pool for snapshot serialization                                                  |
| Snapshots        | quantization to `u16`, **delta** against the snapshot acknowledged by the client, **interest management** (radius 600, per-entity limits)                                                                                      |
| Client           | headless library and bot: **prediction + reconciliation**, **entity interpolation** (3 ticks = 100 ms), automatic reconnect                                                                                                   |
| Lag compensation | the server rewinds the victim's position to the tick the eating player saw (limited to 10 ticks)                                                                                                                              |
| Verification     | 31 tests (24 unit and 7 integration), benchmarks in CI                                                                                                                                                                        |

## Live demo

**[Open the live demo](https://chevvyokk.github.io/swarm-arena-netcode/)** - a static page, nothing to install.

The page runs the server, a mouse-controlled player and up to 150 bots inside the browser. The server simulation, snapshot codec, handshake, `Connection`, `Client`, `Predictor`, `Interpolator` and `Conditioner` are this repository's C++ sources compiled to WebAssembly with Emscripten (see [`web/demo.cpp`](web/demo.cpp)); they are not reimplemented in JavaScript. JavaScript only draws the canvas and the charts. Sliders change loss (0-30%), latency (0-200 ms) and jitter live; toggles switch prediction, interpolation and lag compensation so you can see what breaks without each. Server truth, your client's view and your predicted circle are separate layers, and charts show RTT, observed loss, reconciliation error and server tick time.

What differs from the native build, honestly: datagrams travel through an in-memory network (`src/net/memnet.hpp`) instead of UDP sockets, and the server is driven by `Server::pump()` on the page's main thread instead of its two threads. The prediction and interpolation toggles change what is drawn (the client keeps computing both); lag compensation is a real server-side switch. Built and deployed by [`pages.yml`](.github/workflows/pages.yml).

## Architecture

```mermaid
flowchart LR
  subgraph Clients["Clients (UDP, loopback in tests)"]
    B1["Bot / Client: prediction, interpolation"]
    B2["..."]
  end
  subgraph Server
    direction TB
    IO["I/O thread: Transport + conditioner, handshake, Connection (ack, reliable), packet parsing and assembly"]
    Q1[("SPSC: SimEvent")]
    Q2[("SPSC: OutMsg")]
    SIM["Simulation thread, 30 Hz: Simulation (world, lag comp), per-client snapshot and delta"]
    POOL["ThreadPool: snapshot serialization (optional)"]
  end
  B1 <-- "Data / Snapshot / Input" --> IO
  B2 <--> IO
  IO -- "join, leave, input" --> Q1 --> SIM
  SIM -- "snapshot, reliable, kick" --> Q2 --> IO
  SIM <-. "parallel_for over clients" .-> POOL
```

- **The I/O thread** owns the socket, the connection table and all protocol state (seq/ack, reliable channel). It does not touch the game state.
- **The simulation thread** owns the world. It takes events from the queue, makes a step, builds the full snapshot of the tick and, for each client, encodes its visible part as a delta; the finished bytes go to the outgoing queue.
- There are no mutexes between the threads: two SPSC queues ([ADR 0001](docs/adr/0001-thread-communication.md), in Russian).

## How it works

### Tick and input

The client sends an input `{seq, target (tx, ty), view_tick}` 30 times per second; every packet carries **all inputs that are not yet acknowledged** (up to 8), so losing one packet costs nothing. The server applies an input **exactly once per step** (`step_move`) in `seq` order. This "input-driven simulation" ([ADR 0002](docs/adr/0002-input-driven-simulation-and-snapshots.md), in Russian) makes the result independent of when a packet arrives.

### Prediction and reconciliation

1. The client applies the input at once (the same `step_move` function, the same quantized numbers) and puts it in the list of unacknowledged inputs.
2. Every snapshot carries `last_input_seq`, the last input the server has already applied at that tick.
3. The client drops the acknowledged inputs, **resets its position to the server's** and **replays** the remaining ones.

If the rules are the same, the result matches the prediction and the player sees no correction. If not (for example, the server grew the player after eating food), the correction is applied at once. Measured result at 20% loss: the mean correction is about 0.02 units, the maximum 0.63 (world of 3000 units, speed 6 per step).

### Interpolation

Other players are drawn `kInterpDelayTicks = 3` ticks (100 ms) in the past and interpolated between the two snapshots around the render time. Gaps from lost snapshots are covered by linear interpolation across them. There is no extrapolation.

### Lag compensation

The client adds to every input the tick it **saw on screen** (`view_tick`). When the server checks "A ate B", it compares A's **current** position with B's position **at that moment** (linear interpolation over a history of 16 ticks). The rewind is limited to 10 ticks (about 333 ms). Without the rewind, high latency for the eating player would make the target unreachable; with it, the victim pays the price and is sometimes "eaten around the corner". Three tests show the behavior: eaten with the rewind, not eaten without it, and a "kill in the distant past" is bounded.

### Delta snapshots

The client reports `ack_tick` (the newest snapshot it applied). The server encodes the current visible set as a difference from the visible set at tick `ack_tick`: a mask of changed player fields, removed ids, new food. If there is no base (the first snapshot, a lost one, older than 32 ticks), a full snapshot is sent. Format and invariants: [docs/protocol.md](docs/protocol.md) (in Russian).

## Benchmarks

**Hardware.** GitHub Actions, `ubuntu-latest`: 4 vCPUs, 16 GB RAM; in the run below the processor is AMD EPYC 9V45 96-Core, `gcc 15.2.0`, CMake `Release` (`-O3`). The server and all bots run **on one machine** (loopback, real UDP sockets), so the server tick includes the pressure from the bots; the network has no loss. The measurement window is 20 s after a 6 s warm-up, when all bots have already joined. Source: CI run [46880891851](https://github.com/ChevvyOkK/swarm-arena-netcode/actions/runs/46880891851), artifact `bench-results`.

**What "tick time" means:** from the start of processing incoming events until all snapshots are put in the outgoing queue (simulation step + building visible sets + delta encoding for each client), without waiting for the next tick. The tick budget is 33333 µs.

| Bots | Serialization threads | p50, µs | p95, µs | p99, µs | max, µs | Ticks over budget | Server→client            | Client→server |
| ---- | --------------------- | ------- | ------- | ------- | ------- | ----------------- | ------------------------ | ------------- |
| 50   | 0                     | 101.9   | 123.8   | 134.7   | 291.0   | 0                 | 2241 B/s (17.9 kbit/s)   | 1247 B/s      |
| 200  | 0                     | 718.5   | 936.1   | 1174.5  | 1820.6  | 0                 | 6140 B/s (49.1 kbit/s)   | 1431 B/s      |
| 500  | 0                     | 2801.5  | 3144.5  | 3620.4  | 6102.9  | 0                 | 15474 B/s (123.8 kbit/s) | 1190 B/s      |
| 500  | 3                     | 1669.3  | 2099.2  | 2660.7  | 3850.3  | 0                 | 15954 B/s (127.6 kbit/s) | 1198 B/s      |

What the table actually supports:

- With 500 bots, the p99 tick is about 11% of the budget (3.6 ms of 33.3), and no tick exceeded the budget in a window of 600 ticks.
- Tick time grows linearly, and even slightly faster than the number of clients: a visible set and a delta are computed for each client.
- With 500 bots, the thread pool for serialization lowers p50 from 2.8 to 1.7 ms and p99 from 3.6 to 2.7 ms. On 4 vCPUs that are also shared with the bots, this is a moderate gain; it is not needed for 50-200 clients, so it is off by default.
- Incoming traffic from a client (1.2-1.4 KB/s) and the packet count (30 per second client→server) show that the load generator was not the bottleneck. Server→client is 30-36 packets per second: to the 30 snapshots are added packets with reliable messages for deaths and player joins. The growth in bytes per client from 50 to 500 bots is apparently explained by the growing number of players within view range (this is a hypothesis: the number of visible players was not counted directly during the measurement).

What these numbers do not show: behavior under loss and high latency under load (the bots are on loopback), operation on several physical machines, Windows. GitHub runners are heterogeneous: across runs I got EPYC 7763, 9V74, 9V45 and Xeon 8573C, so absolute values differ between runs; reproduce on your own machine (`swarm_bench --bots 500 --threads 3`).

To reproduce, see [Build and run](#build-and-run).

## Tests and CI

- **31 tests**, of which 24 are unit tests (codec, visibility, SPSC and thread pool, simulation, predictor, interpolator, lag compensation, network) and 7 are integration tests.
- The integration tests start a real server and clients over UDP on loopback: a handshake over a raw socket, a timeout, joining with a bitwise comparison of the world, **convergence at 0% / 5% / 20% loss** (8 bots, 40 ms delay in each direction, 10 ms jitter), reconnect with resume.
- Convergence checks: (1) the world decoded by the client matches the server's bit for bit, (2) the predicted position differs from the server's by less than 2 units after stopping (measured value 0.000), (3) the mean reconciliation correction is < 1 and the maximum < 40 (measured ≈ 0.6), (4) the interpolation clock stays about 100 ms behind, (5) the loss conditions were actually applied (the count of packets dropped by the conditioner is > 0).
- CI ([.github/workflows/ci.yml](.github/workflows/ci.yml)): Linux gcc, Linux clang, **Windows MSVC**, **ASan + UBSan**, **TSan**, benchmarks.

## Build and run

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure       # unit + integration
./build/swarm_server --port 7777                 # server
./build/swarm_bench --bots 500 --threads 3 --warmup 6 --seconds 20
```

Sanitizers: `-DSA_SANITIZE="address,undefined"` or `-DSA_SANITIZE=thread` (clang).

## Engineering Decisions

- **SPSC queues instead of a mutex** between I/O and simulation: the simulation thread must not wait for the network thread, and the shape of the problem is exactly "one producer, one consumer". Rationale, overflow behavior and risks: [ADR 0001](docs/adr/0001-thread-communication.md) (in Russian).
- **One step per input, deltas from an acknowledged base, interest management, bounded rewind:** [ADR 0002](docs/adr/0002-input-driven-simulation-and-snapshots.md) (in Russian).
- **`u16` quantization (step 0.05)** and integer visibility checks: the server and the client compute the same set with no rounding errors.
- **The base visible set is recomputed**, not stored per client: memory does not depend on the number of clients.
- **The reliable channel is only for rare events**, snapshots are not resent: TCP head-of-line blocking is not needed here.
- **The thread pool is off by default:** it should be enabled based on a benchmark, not "just in case".
- **A custom micro test framework** (`tests/minitest.hpp`, about 60 lines) instead of an external dependency: the build needs no network, and the output is easy to read in the CI log.
- **Differences from the original rules.** The radius is capped (200), and a newly spawned player has 2 seconds of invulnerability. Without this the benchmark with 200 and 500 bots degenerated: one player with unbounded growth ate everyone, and the others respawned every tick (30,000 deaths in 30 seconds in the first run, and the clients hardly sent any inputs). The benchmark diagnostics found this, not a review, and they also made it clear that the first numbers would have been meaningless.

## Known Limitations

- **No encryption or authentication of data packets.** The challenge token only protects against address spoofing and amplification during the handshake. An AEAD with a key from the handshake is needed.
- **Tick time is linear in the number of clients.** Visibility is computed by a pass over all players with no spatial grid. With thousands of players a grid or a quadtree will be needed.
- **Interest management selects by id**, not by distance: in a dense crowd (more than 63 players within the radius) some neighbors are not visible, and this is unfair to players with larger ids.
- **The reliable channel is go-back-N with a budget of 300 bytes per packet.** Joining a hall of 500 people delivers the player names in a second or longer. Mass transfer needs a separate scheme.
- **Lag compensation only covers eating players**, with linear interpolation of the history; a victim may be eaten "around the corner".
- **The client clock adjusts by tick number**, and is not synchronized with the server by RTT.
- **Benchmarks run on one machine** (bots and server share the CPU, loopback without loss), Linux only. Loss and delay are checked by correctness tests, not by load.
- **No WebSocket-to-UDP bridge** for the old JS client, and no visualizer.
- The rules differ slightly from the original (the radius is capped, there is protection after spawn), see Engineering Decisions.
- One address, one connection; a client changing its address means a new handshake (resume by `resume_key` softens this).

## Repository layout

```
src/common    bytes, protocol, SipHash, snapshot codec, game rules
src/net       UDP socket, conditioner, transport, Connection (ack, reliable channel)
src/server    server (two threads), simulation, SPSC queue, thread pool
src/client    Client, Predictor, Interpolator, Bot
web           WebAssembly demo (demo.cpp host + index.html renderer)
tools/bench.cpp   benchmark
tests         unit and integration tests
docs          protocol.md, adr/, interview-notes.md, review-M1..M4.md
```

Also: [interview notes](docs/interview-notes.md) (in Russian), per-milestone reviews (in Russian) [M1](docs/review-M1.md), [M2](docs/review-M2.md), [M3](docs/review-M3.md), [M4](docs/review-M4.md).

License: MIT.
