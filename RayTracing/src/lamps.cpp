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

float Distance(const float a[3], const float b[3]) {
  const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
  return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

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
  const float p[3] = {centre[0] + pre[0], centre[1] + pre[1], centre[2] + pre[2]};
  // Column j of the matrix is clip component j's plane (clip = (p, 1) x M, M row-major).
  const auto column = [&](int j, float out[4]) {
    for (int i = 0; i < 4; ++i) out[i] = clip[i * 4 + j];
  };
  float x[4], y[4], z[4], w[4];
  column(0, x);
  column(1, y);
  column(2, z);
  column(3, w);
  float planes[5][4];
  for (int i = 0; i < 4; ++i) {
    planes[0][i] = w[i] + x[i];  // left
    planes[1][i] = w[i] - x[i];  // right
    planes[2][i] = w[i] + y[i];  // bottom
    planes[3][i] = w[i] - y[i];  // top
    planes[4][i] = w[i] - z[i];  // near (reversed Z: z <= w)
  }
  for (const auto& plane : planes) {
    const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
    if (!(length > 0)) continue;
    const float d = (plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] + plane[3]) / length;
    if (d < -radius) return false;
  }
  return true;
}

bool SameLight(const Lamp& a, const Lamp& b) {
  return Distance(a.position, b.position) <= 1.0f &&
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
  std::vector<Lamp> drawn;
  for (const Lamp& l : drawn_in)
    if (std::none_of(drawn.begin(), drawn.end(), [&](const Lamp& d) { return SameLight(d, l); })) drawn.push_back(l);
  stats_.drawn = static_cast<uint32_t>(drawn.size());
  std::vector<bool> matched(drawn.size(), false);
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
      matched[m] = true;
      next.push_back({drawn[m], now, 0,
                      ColourChanged(e.lamp, drawn[m], settings.colour_change) ? settings.mark_updates : e.mark_left,
                      true});
      continue;
    }
    float centre[3], radius = 0;
    CullSphere(e.lamp, centre, &radius);
    if (SphereInView(clip, pre, centre, radius)) {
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
  const auto nearness = [&](const Entry& e) {
    float centre[3], radius = 0;
    CullSphere(e.lamp, centre, &radius);
    return Distance(camera, centre) - radius;
  };
  std::stable_sort(next.begin(), next.end(),
                   [&](const Entry& a, const Entry& b) { return nearness(a) < nearness(b); });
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

}  // namespace ff7rt::lamps
