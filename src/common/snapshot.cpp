#include "snapshot.hpp"

#include <algorithm>

#include "game.hpp"

namespace sa {

namespace {

constexpr int64_t kViewQ = static_cast<int64_t>(kViewRadius / kQuantum);

template <class T>
const T* find_by_id(const std::vector<T>& v, uint16_t id) {
  auto it = std::lower_bound(v.begin(), v.end(), id,
                             [](const T& e, uint16_t key) { return e.id < key; });
  if (it != v.end() && it->id == id) return &*it;
  return nullptr;
}

template <class T>
bool within(const T& e, int64_t cx, int64_t cy) {
  const int64_t dx = static_cast<int64_t>(e.x) - cx;
  const int64_t dy = static_cast<int64_t>(e.y) - cy;
  return dx * dx + dy * dy <= kViewQ * kViewQ;
}

// Two-pointer diff of id-sorted vectors: ids only in base are "removed";
// entries new or different in cur are "changed" (with their base entry, if any).
template <class T>
void diff_sorted(const std::vector<T>* base, const std::vector<T>& cur,
                 std::vector<uint16_t>& removed, std::vector<std::pair<const T*, const T*>>& changed) {
  static const std::vector<T> empty;
  const std::vector<T>& b = base ? *base : empty;
  size_t i = 0, j = 0;
  while (i < b.size() || j < cur.size()) {
    if (j == cur.size() || (i < b.size() && b[i].id < cur[j].id)) {
      removed.push_back(b[i].id);
      ++i;
    } else if (i == b.size() || cur[j].id < b[i].id) {
      changed.emplace_back(&cur[j], nullptr);
      ++j;
    } else {
      if (!(b[i] == cur[j])) changed.emplace_back(&cur[j], &b[i]);
      ++i;
      ++j;
    }
  }
}

template <class T>
void remove_ids(std::vector<T>& v, const std::vector<uint16_t>& ids) {
  v.erase(std::remove_if(v.begin(), v.end(),
                         [&](const T& e) {
                           return std::find(ids.begin(), ids.end(), e.id) != ids.end();
                         }),
          v.end());
}

template <class T>
T* upsert(std::vector<T>& v, uint16_t id, bool& created) {
  auto it = std::lower_bound(v.begin(), v.end(), id,
                             [](const T& e, uint16_t key) { return e.id < key; });
  if (it != v.end() && it->id == id) {
    created = false;
    return &*it;
  }
  created = true;
  it = v.insert(it, T{});
  it->id = id;
  return &*it;
}

}  // namespace

VisibleSet compute_visible(const WorldSnapshot& s, uint16_t self_id) {
  VisibleSet v;
  const PlayerQ* self = find_by_id(s.players, self_id);
  if (!self) return v;
  const int64_t cx = self->x, cy = self->y;
  size_t others = 0;
  for (const PlayerQ& p : s.players) {
    if (p.id == self_id) {
      v.players.push_back(p);
    } else if (others + 1 < kMaxVisiblePlayers && within(p, cx, cy)) {
      v.players.push_back(p);
      ++others;
    }
  }
  for (const FoodQ& f : s.food) {
    if (v.food.size() >= kMaxVisibleFood) break;
    if (within(f, cx, cy)) v.food.push_back(f);
  }
  return v;
}

void encode_snapshot(ByteWriter& w, const SnapshotHeader& h, const VisibleSet& cur,
                     const VisibleSet* base) {
  w.u32(h.tick);
  w.u32(h.baseline_tick);
  w.u32(h.last_input_seq);

  std::vector<uint16_t> removed;
  std::vector<std::pair<const PlayerQ*, const PlayerQ*>> changed;
  diff_sorted(base ? &base->players : nullptr, cur.players, removed, changed);
  w.u8(static_cast<uint8_t>(removed.size()));
  for (uint16_t id : removed) w.u16(id);
  w.u8(static_cast<uint8_t>(changed.size()));
  for (const auto& c : changed) {
    const PlayerQ& p = *c.first;
    const PlayerQ* b = c.second;
    uint8_t mask = 0;
    if (!b || b->x != p.x) mask |= 1;
    if (!b || b->y != p.y) mask |= 2;
    if (!b || b->r != p.r) mask |= 4;
    w.u16(p.id);
    w.u8(mask);
    if (mask & 1) w.u16(p.x);
    if (mask & 2) w.u16(p.y);
    if (mask & 4) w.u16(p.r);
  }

  std::vector<uint16_t> removed_food;
  std::vector<std::pair<const FoodQ*, const FoodQ*>> changed_food;
  diff_sorted(base ? &base->food : nullptr, cur.food, removed_food, changed_food);
  w.u8(static_cast<uint8_t>(removed_food.size()));
  for (uint16_t id : removed_food) w.u16(id);
  w.u8(static_cast<uint8_t>(changed_food.size()));
  for (const auto& c : changed_food) {
    w.u16(c.first->id);
    w.u16(c.first->x);
    w.u16(c.first->y);
  }
}

bool decode_snapshot_header(ByteReader& r, SnapshotHeader& h) {
  h.tick = r.u32();
  h.baseline_tick = r.u32();
  h.last_input_seq = r.u32();
  return r.ok();
}

bool decode_snapshot_body(ByteReader& r, const VisibleSet* base, VisibleSet& out) {
  out = base ? *base : VisibleSet{};

  std::vector<uint16_t> removed;
  const uint8_t n_removed = r.u8();
  for (uint8_t i = 0; i < n_removed; ++i) removed.push_back(r.u16());
  if (!r.ok()) return false;
  remove_ids(out.players, removed);

  const uint8_t n_changed = r.u8();
  for (uint8_t i = 0; i < n_changed; ++i) {
    const uint16_t id = r.u16();
    const uint8_t mask = r.u8();
    uint16_t x = 0, y = 0, rad = 0;
    if (mask & 1) x = r.u16();
    if (mask & 2) y = r.u16();
    if (mask & 4) rad = r.u16();
    if (!r.ok()) return false;
    bool created = false;
    PlayerQ* p = upsert(out.players, id, created);
    if (created && mask != 7) return false;  // new entity must carry all fields
    if (mask & 1) p->x = x;
    if (mask & 2) p->y = y;
    if (mask & 4) p->r = rad;
  }

  removed.clear();
  const uint8_t n_removed_food = r.u8();
  for (uint8_t i = 0; i < n_removed_food; ++i) removed.push_back(r.u16());
  if (!r.ok()) return false;
  remove_ids(out.food, removed);

  const uint8_t n_food = r.u8();
  for (uint8_t i = 0; i < n_food; ++i) {
    const uint16_t id = r.u16();
    const uint16_t x = r.u16();
    const uint16_t y = r.u16();
    if (!r.ok()) return false;
    bool created = false;
    FoodQ* f = upsert(out.food, id, created);
    f->x = x;
    f->y = y;
  }
  return r.ok();
}

}  // namespace sa
