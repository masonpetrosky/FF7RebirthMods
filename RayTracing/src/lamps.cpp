// SPDX-License-Identifier: MIT

#include "lamps.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ff7rt::lamps {
namespace {

bool Finite(const float* v, int n) {
  for (int i = 0; i < n; ++i)
    if (!std::isfinite(v[i])) return false;
  return true;
}

float DistanceSq(const float a[3], const float b[3]) {
  const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
  return dx * dx + dy * dy + dz * dz;
}

float Distance(const float a[3], const float b[3]) { return std::sqrt(DistanceSq(a, b)); }

// Five normalized frustum planes (left, right, bottom, top, near) from clip = (translated, 1) x M.
struct Frustum {
  float planes[5][4];
  float pre[3];
  bool valid[5];

  Frustum(const float clip[16], const float pre_in[3]) {
    memcpy(pre, pre_in, sizeof(pre));
    float x[4], y[4], z[4], w[4];
    for (int i = 0; i < 4; ++i) {
      x[i] = clip[i * 4 + 0];
      y[i] = clip[i * 4 + 1];
      z[i] = clip[i * 4 + 2];
      w[i] = clip[i * 4 + 3];
    }
    for (int i = 0; i < 4; ++i) {
      planes[0][i] = w[i] + x[i];  // left
      planes[1][i] = w[i] - x[i];  // right
      planes[2][i] = w[i] + y[i];  // bottom
      planes[3][i] = w[i] - y[i];  // top
      planes[4][i] = w[i] - z[i];  // near (reversed Z: z <= w)
    }
    for (int p = 0; p < 5; ++p) {
      const float len = std::sqrt(planes[p][0] * planes[p][0] + planes[p][1] * planes[p][1] +
                                  planes[p][2] * planes[p][2]);
      valid[p] = len > 0;
      if (valid[p]) {
        const float inv = 1.0f / len;
        for (int i = 0; i < 4; ++i) planes[p][i] *= inv;
      }
    }
  }

  bool Contains(const float centre[3], float radius) const {
    const float px = centre[0] + pre[0], py = centre[1] + pre[1], pz = centre[2] + pre[2];
    for (int p = 0; p < 5; ++p) {
      if (!valid[p]) continue;
      if (planes[p][0] * px + planes[p][1] * py + planes[p][2] * pz + planes[p][3] < -radius) return false;
    }
    return true;
  }
};

// Whether a lamp's colour moved by more than `limit` of its old value in any channel.
bool ColourChanged(const Lamp& before, const Lamp& now, float limit) {
  for (int i = 0; i < 3; ++i)
    if (std::fabs(now.color[i] - before.color[i]) > limit * std::max(before.color[i], 1e-6f)) return true;
  return false;
}

}  // namespace

bool FromUniforms(const GameUniforms& u, Lamp* lamp) {
  if (!(u.inv_radius > 0) || !std::isfinite(u.inv_radius) || !Finite(u.position, 3) || !Finite(u.color, 3) ||
      !Finite(u.direction, 3) || !Finite(u.spot_angles, 2) || !std::isfinite(u.source_radius))
    return false;
  if (!(u.color[0] > 0 || u.color[1] > 0 || u.color[2] > 0)) return false;  // it lights nothing
  *lamp = {};
  memcpy(lamp->position, u.position, sizeof(lamp->position));
  lamp->inv_radius = u.inv_radius;
  for (int i = 0; i < 3; ++i) lamp->color[i] = std::max(0.0f, u.color[i]);
  lamp->source_radius = std::max(0.0f, u.source_radius);
  lamp->spot_cos = u.spot_angles[0];
  lamp->spot_scale = u.spot_angles[1];
  const float length = std::sqrt(u.direction[0] * u.direction[0] + u.direction[1] * u.direction[1] +
                                 u.direction[2] * u.direction[2]);
  const bool spot = lamp->spot_cos > -2;
  if (spot && !(length > 0)) return false;
  for (int i = 0; i < 3; ++i) lamp->direction[i] = length > 0 ? u.direction[i] / length : 0.0f;
  return true;
}

void CullSphere(const Lamp& lamp, float centre[3], float* radius) {
  const float r = 1.0f / lamp.inv_radius;
  memcpy(centre, lamp.position, 12);
  *radius = r;
  if (!(lamp.spot_cos > -2)) return;  // a point light: its whole radius
  // A spot: the cone's bounding sphere (it shines along -Direction).
  const float c = std::clamp(lamp.spot_cos, -1.0f, 1.0f), s = std::sqrt(std::max(0.0f, 1 - c * c));
  if (c < 0.707107f) {
    for (int i = 0; i < 3; ++i) centre[i] = lamp.position[i] - lamp.direction[i] * r * c;
    *radius = r * s;
  } else {
    const float b = r / (2 * c);
    for (int i = 0; i < 3; ++i) centre[i] = lamp.position[i] - lamp.direction[i] * b;
    *radius = b;
  }
}

bool SphereInView(const float clip[16], const float pre[3], const float centre[3], float radius) {
  return Frustum(clip, pre).Contains(centre, radius);
}

bool SameLight(const Lamp& a, const Lamp& b) {
  const float dx = a.position[0] - b.position[0];
  if (std::fabs(dx) > 1.0f) return false;
  const float dy = a.position[1] - b.position[1];
  if (std::fabs(dy) > 1.0f) return false;
  const float dz = a.position[2] - b.position[2];
  if (std::fabs(dz) > 1.0f) return false;
  return dx * dx + dy * dy + dz * dz <= 1.0f &&
         std::fabs(a.inv_radius - b.inv_radius) <= 0.001f * std::max(a.inv_radius, b.inv_radius);
}

void KeptList::Clear() {
  entries_.clear();
  gone_.clear();
  lamps_.clear();
  given_.clear();
  stats_ = {};
}

void KeptList::Update(const std::vector<Lamp>& drawn_in, const float clip[16], const float pre[3],
                      const float camera[3], double now, const Settings& settings) {
  stats_ = {};
  const Frustum frustum(clip, pre);
  std::vector<Lamp> drawn;
  drawn.reserve(drawn_in.size());
  for (const Lamp& l : drawn_in)
    if (std::none_of(drawn.begin(), drawn.end(), [&](const Lamp& d) { return SameLight(d, l); })) drawn.push_back(l);
  stats_.drawn = static_cast<uint32_t>(drawn.size());
  std::vector<uint8_t> matched(drawn.size(), 0);
  std::vector<Entry> next, gone_now;  // gone_now: the lamps this update drops (lamps build 4: marked as they go)
  next.reserve(entries_.size() + drawn.size());
  for (Entry e : entries_) {
    if (e.mark_left > 0) --e.mark_left;
    size_t m = drawn.size();
    for (size_t i = 0; i < drawn.size(); ++i)
      if (!matched[i] && SameLight(e.lamp, drawn[i])) {
        m = i;
        break;
      }
    if (m < drawn.size()) {  // drawn again: the game's values of this frame, marked anew if its colour moved
      matched[m] = 1;
      next.push_back({drawn[m], now, 0,
                      ColourChanged(e.lamp, drawn[m], settings.colour_change) ? settings.mark_updates : e.mark_left,
                      true});
      continue;
    }
    float centre[3], radius = 0;
    CullSphere(e.lamp, centre, &radius);
    if (frustum.Contains(centre, radius)) {
      if (++e.missed >= settings.missed_frames) {  // the view holds it and the game no longer draws it
        ++stats_.dropped_in_view;
        gone_now.push_back(e);
        continue;
      }
    } else {
      e.missed = 0;
    }
    if (Distance(camera, centre) - radius > settings.reach) {
      ++stats_.dropped_far;
      gone_now.push_back(e);
      continue;
    }
    if (now - e.last_drawn > settings.keep_seconds) {
      ++stats_.dropped_old;
      gone_now.push_back(e);
      continue;
    }
    e.was_kept = true;
    next.push_back(e);
  }
  for (size_t i = 0; i < drawn.size(); ++i)  // a new lamp, marked
    if (!matched[i]) next.push_back({drawn[i], now, 0, settings.mark_updates, false});
  // Precompute each lamp's distance once (avoids O(N log N) CullSphere + sqrt calls inside the comparator).
  std::vector<std::pair<float, size_t>> order;
  order.reserve(next.size());
  for (size_t i = 0; i < next.size(); ++i) {
    float centre[3], radius = 0;
    CullSphere(next[i].lamp, centre, &radius);
    order.push_back({Distance(camera, centre) - radius, i});
  }
  std::stable_sort(order.begin(), order.end(),
                   [](const std::pair<float, size_t>& a, const std::pair<float, size_t>& b) {
                     return a.first < b.first;
                   });
  std::vector<Entry> sorted;
  sorted.reserve(next.size());
  for (const auto& [dist, idx] : order) sorted.push_back(next[idx]);
  next.swap(sorted);
  const size_t cap = std::min<size_t>(settings.max_kept, kMaxLamps);
  if (next.size() > cap) {
    stats_.over = static_cast<uint32_t>(next.size() - cap);
    // Past the cap: a lamp kept until now goes; a new one was never in the probes (lamps build 5).
    for (auto it = next.begin() + static_cast<std::ptrdiff_t>(cap); it != next.end(); ++it)
      if (it->was_kept) gone_now.push_back(*it);
    next.resize(cap);
  }
  // A new lamp kept: one lately gone is no longer gone. (A new lamp past the cap leaves a gone one's mark running.)
  for (const Entry& e : next)
    if (!e.was_kept)
      gone_.erase(std::remove_if(gone_.begin(), gone_.end(), [&](const Entry& g) { return SameLight(g.lamp, e.lamp); }),
                  gone_.end());
  entries_ = std::move(next);
  // The lamps gone: the earlier ones' marks run down, this update's start theirs.
  std::vector<Entry> gone;
  for (Entry g : gone_)
    if (--g.mark_left > 0) gone.push_back(g);
  for (Entry g : gone_now) {
    g.mark_left = settings.mark_updates;
    gone.push_back(g);
  }
  gone_ = std::move(gone);
  lamps_.clear();
  for (const Entry& e : entries_) {
    Lamp l = e.lamp;
    l.marked = e.mark_left > 0 ? 1 : 0;
    stats_.marked += l.marked;
    lamps_.push_back(l);
  }
  stats_.kept = static_cast<uint32_t>(lamps_.size());
  given_ = lamps_;
  for (const Entry& g : gone_) {
    if (given_.size() >= kMaxGiven) break;
    Lamp l = g.lamp;
    for (float& c : l.color) c = 0;
    l.marked = 1;
    given_.push_back(l);
  }
  stats_.gone = static_cast<uint32_t>(gone_.size());
}

void BuildGrid(const Lamp* lamps, uint32_t count, std::vector<uint8_t>* out) {
  const size_t start = out->size();
  out->resize(start + kGridHeaderBytes, 0);
  if (lamps == nullptr || count == 0) return;
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  std::vector<float> spheres(size_t{count} * 4);
  for (uint32_t i = 0; i < count; ++i) {
    float* c = &spheres[size_t{i} * 4];
    CullSphere(lamps[i], c, &c[3]);
    for (int a = 0; a < 3; ++a) {
      lo[a] = std::min(lo[a], c[a] - c[3]);
      hi[a] = std::max(hi[a], c[a] + c[3]);
    }
  }
  // The cell: the cube root of the box's volume over the cells allowed, at least kGridMinCell, grown until the cells
  // along each axis multiply to at most kGridMaxCells.
  float extent[3];
  for (int a = 0; a < 3; ++a) extent[a] = std::max(hi[a] - lo[a], 1.0f);
  float cell = std::max(kGridMinCell, std::cbrt(extent[0] * extent[1] * extent[2] / kGridMaxCells));
  uint32_t dims[3];
  for (;;) {
    uint64_t cells = 1;
    for (int a = 0; a < 3; ++a) {
      dims[a] = std::max(1u, static_cast<uint32_t>(std::ceil(extent[a] / cell)));
      cells *= dims[a];
    }
    if (cells <= kGridMaxCells) break;
    cell *= 1.05f;
  }
  const uint32_t cells = dims[0] * dims[1] * dims[2];
  // Two-pass flat counting sort into `out` (zero per-cell heap allocations, byte-identical to per-cell vectors).
  const float inv_cell = 1.0f / cell;
  uint32_t counts[kGridMaxCells];
  memset(counts, 0, size_t{cells} * sizeof(uint32_t));
  struct LampBox {
    int first[3], last[3];
  };
  LampBox boxes[kMaxGiven];
  const uint32_t capped = std::min(count, kMaxGiven);
  std::vector<LampBox> extra_boxes;
  LampBox* box_ptr = count <= kMaxGiven ? boxes : (extra_boxes.resize(count), extra_boxes.data());
  size_t entries = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const float* c = &spheres[size_t{i} * 4];
    const float r = c[3], r2 = r * r;
    int (&first)[3] = box_ptr[i].first;
    int (&last)[3] = box_ptr[i].last;
    for (int a = 0; a < 3; ++a) {
      first[a] = std::clamp(static_cast<int>(std::floor((c[a] - r - lo[a]) * inv_cell)), 0, static_cast<int>(dims[a]) - 1);
      last[a] = std::clamp(static_cast<int>(std::floor((c[a] + r - lo[a]) * inv_cell)), 0, static_cast<int>(dims[a]) - 1);
    }
    for (int z = first[2]; z <= last[2]; ++z) {
      const float zlo = lo[2] + z * cell, dz = c[2] - std::clamp(c[2], zlo, zlo + cell), dz2 = dz * dz;
      if (dz2 > r2) continue;
      for (int y = first[1]; y <= last[1]; ++y) {
        const float ylo = lo[1] + y * cell, dy = c[1] - std::clamp(c[1], ylo, ylo + cell), dyz2 = dz2 + dy * dy;
        if (dyz2 > r2) continue;
        const size_t row = (size_t{static_cast<uint32_t>(z)} * dims[1] + y) * dims[0];
        for (int x = first[0]; x <= last[0]; ++x) {
          const float xlo = lo[0] + x * cell, dx = c[0] - std::clamp(c[0], xlo, xlo + cell);
          if (dyz2 + dx * dx > r2) continue;
          ++counts[row + x];
          if (++entries > kGridMaxEntries) return;  // the header alone: every lamp tested
        }
      }
    }
  }
  struct Header {
    float origin[3];
    float inv_cell;
    uint32_t dims[3];
    uint32_t entries_at;
  } header = {{lo[0], lo[1], lo[2]}, inv_cell, {dims[0], dims[1], dims[2]}, kGridHeaderBytes + cells * 8};
  static_assert(sizeof(Header) == kGridHeaderBytes, "the grid's header");
  out->resize(start + kGridHeaderBytes + size_t{cells} * 8 + entries * 4);
  memcpy(out->data() + start, &header, sizeof(header));
  uint32_t* table = reinterpret_cast<uint32_t*>(out->data() + start + kGridHeaderBytes);
  uint32_t* list = reinterpret_cast<uint32_t*>(out->data() + start + header.entries_at);
  uint32_t write_at[kGridMaxCells];
  uint32_t next = 0;
  for (uint32_t k = 0; k < cells; ++k) {
    table[k * 2] = next;
    table[k * 2 + 1] = counts[k];
    write_at[k] = next;
    next += counts[k];
  }
  (void)capped;
  for (uint32_t i = 0; i < count; ++i) {
    const float* c = &spheres[size_t{i} * 4];
    const float r = c[3], r2 = r * r;
    const int (&first)[3] = box_ptr[i].first;
    const int (&last)[3] = box_ptr[i].last;
    for (int z = first[2]; z <= last[2]; ++z) {
      const float zlo = lo[2] + z * cell, dz = c[2] - std::clamp(c[2], zlo, zlo + cell), dz2 = dz * dz;
      if (dz2 > r2) continue;
      for (int y = first[1]; y <= last[1]; ++y) {
        const float ylo = lo[1] + y * cell, dy = c[1] - std::clamp(c[1], ylo, ylo + cell), dyz2 = dz2 + dy * dy;
        if (dyz2 > r2) continue;
        const size_t row = (size_t{static_cast<uint32_t>(z)} * dims[1] + y) * dims[0];
        for (int x = first[0]; x <= last[0]; ++x) {
          const float xlo = lo[0] + x * cell, dx = c[0] - std::clamp(c[0], xlo, xlo + cell);
          if (dyz2 + dx * dx > r2) continue;
          list[write_at[row + x]++] = i;
        }
      }
    }
  }
}

}  // namespace ff7rt::lamps
