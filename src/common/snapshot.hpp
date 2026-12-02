#pragma once
// World snapshots, interest management and delta compression.
//
// The server keeps a ring of full WorldSnapshots (quantized, sorted by id).
// For each client it sends the *visible subset* (players/food within
// kViewRadius of the client's own player) encoded as a delta against the
// snapshot the client last acknowledged (its "baseline"). The baseline's
// visible subset is recomputed deterministically on the server from the
// stored full snapshot, so no per-client history is stored.
#include <cstdint>
#include <vector>

#include "bytes.hpp"

namespace sa {

struct PlayerQ {
  uint16_t id = 0;
  uint16_t x = 0, y = 0, r = 0;  // quantized (see game.hpp)
  bool operator==(const PlayerQ& o) const {
    return id == o.id && x == o.x && y == o.y && r == o.r;
  }
};

struct FoodQ {
  uint16_t id = 0;
  uint16_t x = 0, y = 0;
  bool operator==(const FoodQ& o) const { return id == o.id && x == o.x && y == o.y; }
};

struct WorldSnapshot {
  uint32_t tick = 0;
  std::vector<PlayerQ> players;  // sorted by id
  std::vector<FoodQ> food;       // sorted by id
};

struct VisibleSet {
  std::vector<PlayerQ> players;  // sorted by id
  std::vector<FoodQ> food;       // sorted by id
  bool operator==(const VisibleSet& o) const { return players == o.players && food == o.food; }
};

// Everything within the view radius of `self_id`'s player (self always
// included), capped to kMaxVisiblePlayers / kMaxVisibleFood in id order.
// Empty if self_id is not in the snapshot.
VisibleSet compute_visible(const WorldSnapshot& s, uint16_t self_id);

struct SnapshotHeader {
  uint32_t tick = 0;
  uint32_t baseline_tick = 0;     // 0 = full snapshot
  uint32_t last_input_seq = 0;    // last input of the recipient applied by the server
};

// `base` may be null (full snapshot). Layout in docs/protocol.md.
void encode_snapshot(ByteWriter& w, const SnapshotHeader& h, const VisibleSet& cur,
                     const VisibleSet* base);

bool decode_snapshot_header(ByteReader& r, SnapshotHeader& h);
// Applies the delta in `r` on top of `base` (null = empty). False if malformed.
bool decode_snapshot_body(ByteReader& r, const VisibleSet* base, VisibleSet& out);

}  // namespace sa
