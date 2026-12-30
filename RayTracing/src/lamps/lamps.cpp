// SPDX-License-Identifier: MIT

#include "lamps/lamps.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>
#include <utility>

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

float Distance(const float a[3], const float b[3]) {
  return std::sqrt(DistanceSq(a, b));
}

// At the edge of the view a missing lamp may just have been culled. Look for independent evidence of motion:
// another light followed in view, travelling in the same direction (within six degrees) at a comparable speed.
// Two vehicles can be flying in formation at different speeds. A change of radius alone is not movement.
bool MovesWith(const Lamp& a, const Lamp& b, const Lamp& other, const Lamp& now) {
  const float d2 = DistanceSq(a.position, b.position), other2 = DistanceSq(other.position, now.position);
  if (std::min(d2, other2) <= 1 || std::max(d2, other2) > 4 * std::min(d2, other2)) return false;
  float dot = 0;
  for (int k = 0; k < 3; ++k) dot += (b.position[k] - a.position[k]) * (now.position[k] - other.position[k]);
  return dot > 0 && dot * dot >= 0.99f * d2 * other2;
}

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
      const float len =
          std::sqrt(planes[p][0] * planes[p][0] + planes[p][1] * planes[p][1] + planes[p][2] * planes[p][2]);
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

// Whether a lamp gives another light: more than `share` of what it gives or gave is new or gone. (A flame's flicker is
// less: from one frame of a cut to the next the lamps of Kalm's inn moved by a tenth, 2026-12-25.)
bool OtherLight(const float before[3], const float now[3], float share) {
  constexpr float kWeights[3] = {0.2126f, 0.7152f, 0.0722f};
  float change = 0, was = 0, is = 0;
  for (int i = 0; i < 3; ++i) {
    change += kWeights[i] * std::fabs(now[i] - before[i]);
    was += kWeights[i] * before[i];
    is += kWeights[i] * now[i];
  }
  return change > share * std::max(was, is);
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
  const float length =
      std::sqrt(u.direction[0] * u.direction[0] + u.direction[1] * u.direction[1] + u.direction[2] * u.direction[2]);
  const bool spot = lamp->spot_cos > -2;
  if (spot && !(length > 0)) return false;
  // (A point light's words for a cone hold what a lifted one has: lamp_lift.hpp.)
  if (!spot) lamp->spot_scale = 0;
  // The game's 0x20000 bit requests shadow attenuation. Among spots without it, the cabin's
  // fill lights have sources of 40-60 cm, the ordinary fixtures in the four references at
  // most 25 cm. Classify the source independently of the shadow ray's adjustable clearance.
  constexpr float kFixtureRadius = 25.0f;
  const bool shadowed = (u.context_bits & 0x20000) != 0;
  lamp->extra = shadowed ? -1.0f : spot && lamp->source_radius > kFixtureRadius ? 1.0f : 0.0f;
  for (int i = 0; i < 3; ++i) lamp->direction[i] = spot ? u.direction[i] / length : 0.0f;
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

void ViewSphere(const Lamp& lamp, float centre[3], float* radius) {
  if (lamp.FoundKey() == 0) {
    CullSphere(lamp, centre, radius);
    return;
  }
  memcpy(centre, lamp.position, 12);
  *radius = lamp.source_radius;
}

bool SphereInView(const float clip[16], const float pre[3], const float centre[3], float radius) {
  return Frustum(clip, pre).Contains(centre, radius);
}

bool ScreenBox(const Lamp& lamp, const float* clip, const float pre[3], const float camera[3], const float viewport[4],
               const Box& bounds, Box* out, float* edge) {
  float centre[3] = {}, radius = 0.0f;
  CullSphere(lamp, centre, &radius);
  *edge = Distance(centre, camera) - radius;
  if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return false;
  if (clip == nullptr) {
    *out = bounds;
    return true;
  }
  const float* m = clip;
  const float r = radius * 1.02f;
  if (!SphereInView(m, pre, centre, r)) return false;
  const float tx = centre[0] + pre[0], ty = centre[1] + pre[1], tz = centre[2] + pre[2];
  if (tx * m[3] + ty * m[7] + tz * m[11] + m[15] + r <= 1.0f) return false;  // behind the near plane
  float min_u = 1e9f, max_u = -1e9f, min_v = 1e9f, max_v = -1e9f;
  for (int ix = -1; ix <= 1; ix += 2) {
    for (int iy = -1; iy <= 1; iy += 2) {
      for (int iz = -1; iz <= 1; iz += 2) {
        const float x = tx + ix * r, y = ty + iy * r, z = tz + iz * r;
        const float w = x * m[3] + y * m[7] + z * m[11] + m[15];
        if (w <= 1.0f) {  // the box crosses the near plane
          *out = bounds;
          return true;
        }
        const float u = 0.5f + 0.5f * ((x * m[0] + y * m[4] + z * m[8] + m[12]) / w);
        const float v = 0.5f - 0.5f * ((x * m[1] + y * m[5] + z * m[9] + m[13]) / w);
        min_u = std::min(min_u, u);
        max_u = std::max(max_u, u);
        min_v = std::min(min_v, v);
        max_v = std::max(max_v, v);
      }
    }
  }
  constexpr int32_t kPad = 4;
  const auto at = [](float f) { return static_cast<int32_t>(std::clamp(f, -1.0e9f, 1.0e9f)); };
  out->left = std::clamp(at(std::floor(viewport[0] + min_u * viewport[2])) - kPad, bounds.left, bounds.right);
  out->top = std::clamp(at(std::floor(viewport[1] + min_v * viewport[3])) - kPad, bounds.top, bounds.bottom);
  out->right = std::clamp(at(std::ceil(viewport[0] + max_u * viewport[2])) + kPad, bounds.left, bounds.right);
  out->bottom = std::clamp(at(std::ceil(viewport[1] + max_v * viewport[3])) + kPad, bounds.top, bounds.bottom);
  return out->right > out->left && out->bottom > out->top;
}

bool NearestPick::Take(uint32_t frame, bool cut, float edge, float screens, uint32_t count, float budget) {
  // A later frame's first lamp. (One that comes late, or whose frame is not known, counts as this frame's.)
  if (const auto ahead = static_cast<int32_t>(frame - frame_); ahead > 0) {
    EndFrame(count, budget);
    if (cut || ahead > 8) bound_ = kNoBound;  // (the last lamps tell nothing of this place)
    frame_ = frame;
  }
  if (noted_.size() < 4096) noted_.push_back({edge, screens});
  // A little over the count and the budget: lamps that cross the bound together in one frame are not cut by the order
  // the game draws them in (which dropped a near lamp for one frame in local_shadow_test's walk); the next frame's
  // bound takes the count again. Far over them for the near lamps of a frame that knows no bound.
  const bool over = bound_ == kNoBound && edge < kNear;
  const uint32_t most = over ? count * kNearOver : count + std::max<uint32_t>(2, count / 8);
  if (taken_ >= most || !(edge < bound_) || spent_ + screens > budget * (over ? float{kNearOver} : 1.25f)) return false;
  ++taken_;
  spent_ += screens;
  return true;
}

// The next frame's bound from this one's lamps.
void NearestPick::EndFrame(uint32_t count, float budget) {
  std::sort(noted_.begin(), noted_.end(), [](const Noted& a, const Noted& b) { return a.edge < b.edge; });
  // The nearest that fit: the first lamp past the count or the budget ends them.
  size_t fit = 0;
  float spent = 0.0f;
  while (fit < noted_.size() && fit < count && spent + noted_[fit].screens <= budget) spent += noted_[fit++].screens;
  if (fit == noted_.size()) {
    bound_ = kNoBound;
  } else if (fit == 0) {
    bound_ = -kNoBound;
  } else {
    const float last = noted_[fit - 1].edge, next = noted_[fit].edge;
    // Lamps as near as each other at the bound: all of them under it, the first drawn taken.
    bound_ = next > last ? 0.5f * (last + next) : std::nextafter(last, kNoBound);
  }
  noted_.clear();
  taken_ = 0;
  spent_ = 0.0f;
}

bool SameLight(const Lamp& a, const Lamp& b) {
  if (a.FoundKey() != b.FoundKey()) return false;
  const float dx = a.position[0] - b.position[0];
  if (std::fabs(dx) > 1.0f) return false;
  const float dy = a.position[1] - b.position[1];
  if (std::fabs(dy) > 1.0f) return false;
  const float dz = a.position[2] - b.position[2];
  if (std::fabs(dz) > 1.0f) return false;
  return dx * dx + dy * dy + dz * dz <= 1.0f &&
         (a.FoundKey() != 0 || std::fabs(a.inv_radius - b.inv_radius) <= 0.001f * std::max(a.inv_radius, b.inv_radius));
}

uint32_t PatternSlots::Take(const Lamp& lamp, uint64_t frame) {
  static_assert((FF7RT_PATTERN_SLOTS & (FF7RT_PATTERN_SLOTS - 1)) == 0);
  uint32_t slot = 0;
  for (uint32_t i = 0; i < slots_.size(); ++i) {
    auto& current = slots_[i];
    if (current.frame < frame && SameLight(current.lamp, lamp)) {
      current.frame = frame;
      return current.lamp.key;
    }
    if (current.frame < slots_[slot].frame) slot = i;
  }
  if (slots_.size() < FF7RT_PATTERN_SLOTS) {
    slot = static_cast<uint32_t>(slots_.size());
    slots_.push_back({});
  } else if (slots_[slot].frame == frame) {
    return 0;  // Never overwrite a slot another draw needs this frame.
  }
  auto& entry = slots_[slot];
  const uint32_t key = FF7RT_PATTERN_BIT | slot | (entry.lamp.key + FF7RT_PATTERN_SLOTS);
  entry = {lamp, frame};
  entry.lamp.key = key;
  return key;
}

void KeptList::Clear() {
  entries_.clear();
  gone_.clear();
  lamps_.clear();
  given_.clear();
  remap_.clear();
  before_.clear();
  stats_ = {};
  last_now_ = -1;
  have_last_view_ = was_new_view_ = false;
}

float FadeShare(float f) {
  f = std::clamp(f, 0.0f, 1.0f);
  return f * f * (3 - 2 * f);
}

// The marks of a recent change (lamp_marks.h), and of the cut that made it.
uint32_t KeptList::ChangeMarks(const Entry& e) {
  const uint32_t tells = e.tell_left != 0 ? FF7RT_LAMP_TELLS : 0;
  if (e.mark_left == 0) return tells;
  const uint32_t cut = e.cut < 0 ? 0 : FF7RT_LAMP_CUT | (static_cast<uint32_t>(e.cut) & 255u) << FF7RT_LAMP_SHOT_SHIFT;
  return FF7RT_LAMP_MARKED | tells | cut;
}

// An entry as the shaders read it: its colour times its fade, its marks beside it (lamp_marks.h).
Lamp KeptList::Given(const Entry& e) const {
  Lamp l = e.lamp;
  float share = FadeShare(e.fade);
  // A game lamp's lift can reach into view even when the game culls the lamp. A glow found in
  // the picture never has a game draw to reconstruct, even on the frame we found it.
  const bool direct = l.FoundKey() == 0 && (e.drawn || (e.lift.times > 0 && !e.leaving));
  l.marked = ChangeMarks(e) | (direct ? 0u : FF7RT_LAMP_NOT_DRAWN);
  if (direct && e.drawn && share < 1) {
    // The direct light divides by the share: held as exactly as the mark holds it, and never nothing.
    const long held = std::clamp(std::lround(share * FF7RT_LAMP_SHARE_WHOLE), 1l, FF7RT_LAMP_SHARE_WHOLE - 1l);
    share = static_cast<float>(held) / FF7RT_LAMP_SHARE_WHOLE;
    l.marked |= static_cast<uint32_t>(held) << FF7RT_LAMP_SHARE_SHIFT;
  }
  for (float& c : l.color) c *= share;
  GiveLift(e.lift, lift_, &l);
  return l;
}

bool KeptList::SeeWhite(const Settings& settings, double dt, bool new_view) {
  late_ = new_view ? settings.late : late_ - (late_ > 0);
  if (!(settings.white > 0) || !std::isfinite(settings.white)) return false;
  const float last = std::exchange(white_, settings.white);
  if (!(last > 0) || new_view) return false;
  if (late_ > 0) return std::fabs(std::log2(white_ / last)) > 0.2f;
  if (settings.white_seconds > 0)
    white_ = last * std::pow(white_ / last, static_cast<float>(1 - std::exp(-dt / settings.white_seconds)));
  return false;
}

void KeptList::Update(const std::vector<Lamp>& drawn_in, const float clip[16], const float pre[3],
                      const float camera[3], double now, const Settings& settings) {
  remap_.assign(given_.size(), ~0u);
  for (size_t i = 0; i < entries_.size(); ++i) entries_[i].prev_given_index = static_cast<uint32_t>(i);
  stats_ = {};
  const Frustum frustum(clip, pre);
  // Build 47: how far a fade moves this update (1 with fade_seconds 0: at once, the rule before).
  const double dt = last_now_ < 0 ? 0.0 : std::max(0.0, now - last_now_);
  last_now_ = now;
  // A new view (the first, or a camera cut's: NewView): its lamps and the fades under way at once, as with
  // fade_seconds 0 (Settings::sure_share).
  const bool new_view = settings.sure_share > 0 && !have_last_view_;
  const bool new_shot = new_view && !was_new_view_;
  was_new_view_ = new_view;
  shot_ += new_shot;
  const int cut = std::exchange(view_shot_, -1);  // the shot this update's changes came with, -1: no cut's
  const float step = settings.fade_seconds > 0 && !new_view ? static_cast<float>(dt / settings.fade_seconds) : 1.0f;
  lift_ = settings.lift;
  const bool late_white = SeeWhite(settings, dt, new_view);
  // The many lights in a hall made both de-duplication and last frame's
  // remap quadratic. SameLight requires X within 1 cm. Search the adjacent
  // 16 cm bins as well, then apply the original key, radius and distance
  // tests. Use the first eligible draw even when chains collide.
  std::vector<Lamp> drawn;
  drawn.reserve(drawn_in.size());
  constexpr uint32_t mask = 1023;
  std::vector<size_t> bins, previous;
  if (drawn_in.size() >= 64) {
    bins.resize(mask + 1, 0);
    previous.reserve(drawn_in.size());
  }
  const auto cell = [](const Lamp& l) {
    // Keep extreme coordinates in the edge bins. All positions passed FromUniforms.
    const float x = std::clamp(l.position[0], -1.e8f, 1.e8f);
    return static_cast<uint32_t>(static_cast<int32_t>(std::floor(x / 16)));
  };
  const auto find_draw = [&](const Lamp& l, const uint8_t* used) {
    const auto matches = [&](size_t i) { return (!used || !used[i]) && SameLight(l, drawn[i]); };
    size_t found = drawn.size();
    if (bins.empty()) {
      for (size_t i = 0; i < found; ++i)
        if (matches(i)) return i;
    } else {
      const uint32_t x = cell(l);
      for (uint32_t i = 0; i < 3; ++i)
        for (size_t j = bins[(x - 1 + i) & mask]; j; j = previous[j - 1])
          if (j - 1 < found && matches(j - 1)) found = j - 1;
    }
    return found;
  };
  for (const Lamp& l : drawn_in) {
    if (find_draw(l, nullptr) != drawn.size()) continue;
    drawn.push_back(l);
    if (!bins.empty()) {
      size_t& head = bins[cell(l) & mask];
      previous.push_back(head);
      head = drawn.size();
    }
  }
  stats_.drawn = static_cast<uint32_t>(drawn.size());
  std::vector<uint8_t> matched(drawn.size(), 0);
  // next: the lamps staying or coming; leaving: those going (build 47: their light fading out); gone_now: the lamps
  // this update drops (lamps build 4: marked as they go).
  std::vector<Entry> next, leaving, gone_now;
  next.reserve(entries_.size() + drawn.size());
  // A lamp surely in a view (Settings::sure_share): its sphere shrunk to that share meets it; with 0, its sphere.
  const float sure = settings.sure_share > 0 ? settings.sure_share : 1.0f;
  // Whether a lamp drawn now and not before came with the view (it was not surely in the last one): at once then.
  const Frustum last_view(last_clip_, last_pre_);
  const auto entered = [&](const Lamp& l) {
    if (!(settings.sure_share > 0)) return false;
    if (!have_last_view_) return true;
    float centre[3], radius = 0;
    ViewSphere(l, centre, &radius);
    return !last_view.Contains(centre, sure * radius);
  };
  // Each entry's lamp drawn now (drawn.size(): none): the same light, in the entries' order; then, of those that moved
  // (Settings::move_near), the nearest of its kind, the nearest pairs first.
  std::vector<size_t> match(entries_.size(), drawn.size());
  for (size_t k = 0; k < entries_.size(); ++k) {
    const size_t i = find_draw(entries_[k].lamp, matched.data());
    match[k] = i;
    if (i < drawn.size()) matched[i] = 1;
  }
  const auto surely_in_view = [&](const Lamp& l) {
    float centre[3], radius = 0;
    ViewSphere(l, centre, &radius);
    return frustum.Contains(centre, sure * radius);
  };
  const auto moved_near = [&](const Entry& e, const Lamp& l, float d2) {
    return e.drawn && d2 <= settings.move_near * settings.move_near && (e.lamp.spot_cos > -2) == (l.spot_cos > -2) &&
           std::fabs(e.lamp.source_radius - l.source_radius) <= 1 + 0.1f * e.lamp.source_radius &&
           l.inv_radius < 2 * e.lamp.inv_radius && e.lamp.inv_radius < 2 * l.inv_radius;
  };
  if (settings.move_near > 0 && !new_shot) {
    std::vector<std::tuple<float, size_t, size_t>> pairs, edge;
    for (size_t k = 0; k < entries_.size(); ++k) {
      if (match[k] != drawn.size()) continue;
      for (size_t i = 0; i < drawn.size(); ++i) {
        if (matched[i]) continue;
        const float d2 = DistanceSq(entries_[k].lamp.position, drawn[i].position);
        if (!moved_near(entries_[k], drawn[i], d2)) continue;
        const Lamp& old = entries_[k].lamp;
        if (surely_in_view(old)) pairs.emplace_back(d2, k, i);
        else if (old.key == drawn[i].key && old.inv_radius == drawn[i].inv_radius &&
                 old.source_radius == drawn[i].source_radius && old.spot_cos == drawn[i].spot_cos &&
                 old.spot_scale == drawn[i].spot_scale && old.extra == drawn[i].extra)
          edge.emplace_back(d2, k, i);
      }
    }
    std::sort(pairs.begin(), pairs.end());
    std::vector<size_t> moving;
    for (const auto& [d2, k, i] : pairs) {
      if (match[k] != drawn.size() || matched[i]) continue;
      match[k] = i;
      matched[i] = 1;
      if (!edge.empty() && d2 > 1) moving.push_back(k);
    }
    // A searchlight that clips the view otherwise leaves a bright copy at each previous position (Chapter 14).
    // Don't use edge matches as evidence for further matches.
    std::sort(edge.begin(), edge.end());
    for (const auto& [d2, k, i] : edge) {
      if (match[k] != drawn.size() || matched[i]) continue;
      for (const size_t other : moving) {
        if (!MovesWith(entries_[k].lamp, drawn[i], entries_[other].lamp, drawn[match[other]])) continue;
        match[k] = i;
        matched[i] = 1;
        break;
      }
    }
  }
  // What a cut changed: counted and marked with its shot, and where its light is or was (Stats::cut_low).
  const auto cut_reaches = [&](const Lamp& l, float lift_reach) {
    float centre[3], radius = 0;
    CullSphere(l, centre, &radius);
    radius = std::max(radius, lift_reach);
    for (int a = 0; a < 3; ++a) {
      stats_.cut_low[a] = std::min(stats_.cut_low[a], centre[a] - 2 * radius);
      stats_.cut_high[a] = std::max(stats_.cut_high[a], centre[a] + 2 * radius);
    }
  };
  const auto with_cut = [&](Entry& e, const Lamp& before) {
    if (cut < 0) return;
    e.cut = cut;
    ++stats_.cut;
    cut_reaches(before, e.lift.reach);
    cut_reaches(e.lamp, e.lift.reach);
  };
  const auto tells = [&](Entry& e) {
    e.tell_left = settings.tell_updates;
    memcpy(e.told, e.lamp.color, sizeof(e.told));
  };
  // A lamp starts going: marked, its fade falling from this update (at once with fade_seconds 0).
  const auto go = [&](Entry e) {
    e.leaving = true;
    e.mark_left = settings.mark_updates;
    tells(e);
    with_cut(e, e.lamp);
    e.fade -= step;
    if (e.fade > 0) leaving.push_back(e);
    else gone_now.push_back(e);
  };
  for (size_t k = 0; k < entries_.size(); ++k) {
    Entry e = entries_[k];
    if (e.mark_left > 0) --e.mark_left;
    if (e.mark_left == 0) e.cut = -1;
    if (e.tell_left > 0) --e.tell_left;
    e.drawn = false;
    const size_t m = match[k];
    if (m < drawn.size()) {  // drawn again: the game's values of this frame, marked anew if its colour moved
      // Build 47: one going comes back from where its fade is, marked (its light changes again); its fade rises below,
      // once the cap has had its say (one drawn past the cap goes on falling, never stuck half-way).
      const bool same = SameLight(e.lamp, drawn[m]);
      const bool changed = e.leaving || !same || ColourChanged(e.lamp, drawn[m], settings.colour_change);
      // (One going that the view has turned back to: there at once, as a new one.)
      const float fade = e.leaving && entered(drawn[m]) ? 1.0f : e.fade;
      Entry kept = e;
      stats_.moved += !same;
      kept.drawn = true;
      kept.shots += e.last_shot != shot_;
      kept.last_shot = shot_;
      kept.lamp = drawn[m];
      kept.last_drawn = now;
      kept.missed = 0;
      kept.mark_left = changed ? settings.mark_updates : e.mark_left;
      if (e.leaving || !same || OtherLight(e.lamp.color, drawn[m].color, 0.5f)) with_cut(kept, e.lamp);
      if (e.leaving || !same || OtherLight(e.told, drawn[m].color, settings.tell_change)) tells(kept);
      kept.was_kept = true;
      kept.fade = fade;
      kept.leaving = false;
      next.push_back(kept);
      continue;
    }
    if (e.leaving) {  // going on, whatever the view
      e.fade -= step;
      if (e.fade > 0) leaving.push_back(e);
      else gone_now.push_back(e);
      continue;
    }
    float centre[3], radius = 0;
    CullSphere(e.lamp, centre, &radius);
    // An in-view lamp absent across a cut belonged to the previous shot.
    // Its replacement arrives at full power, so even one frame of grace
    // doubles key lights. Keep the grace period during normal motion and
    // keep out-of-view lamps for bounce and reflection rays in either case.
    const uint32_t missed_frames = new_view ? 1u : settings.missed_frames;
    if (surely_in_view(e.lamp)) {
      if (++e.missed >= missed_frames) {  // the view surely holds it and the game no longer draws it
        ++stats_.dropped_in_view;
        go(e);
        continue;
      }
    } else {
      e.missed = 0;
      // The last shot's own (Settings::studio_radius).
      if (new_shot &&
          (e.lamp.source_radius > settings.studio_radius || (e.shots < 2 && now - e.came < settings.shot_seconds))) {
        ++stats_.dropped_shot;
        go(e);
        continue;
      }
    }
    if (Distance(camera, centre) - radius > settings.reach) {
      ++stats_.dropped_far;
      go(e);
      continue;
    }
    if (now - e.last_drawn > settings.keep_seconds) {
      ++stats_.dropped_old;
      go(e);
      continue;
    }
    e.was_kept = true;
    next.push_back(e);
  }
  // A new lamp, marked; its light there at once where it came with the view, else coming in from nothing (at once
  // with fade_seconds 0).
  stats_.new_view = new_view;
  // (Found in a cut's picture, some frames after it: with the view too.)
  const auto cuts_late = [&](const Lamp& l) { return l.FoundKey() != 0 && !new_view && late_ > 0; };
  for (size_t i = 0; i < drawn.size(); ++i) {
    if (matched[i]) continue;
    const bool at_once = entered(drawn[i]) || cuts_late(drawn[i]);
    ++stats_.came;
    stats_.came_at_once += at_once;
    Entry e{drawn[i], now, 0, settings.mark_updates, false, at_once ? 1.0f : 0.0f, false, ~0u};
    with_cut(e, e.lamp);
    tells(e);
    e.drawn = true;
    e.last_shot = shot_;
    e.came = now;
    next.push_back(e);
  }
  memcpy(last_clip_, clip, sizeof(last_clip_));
  memcpy(last_pre_, pre, sizeof(last_pre_));
  have_last_view_ = true;
  // The nearest first, by distance less radius (each lamp's distance once: no CullSphere or sqrt in the comparator);
  // build 47: a lamp kept before keep_margin nearer than it is, so a new one takes its place only that much nearer.
  std::vector<std::pair<float, size_t>> order;
  order.reserve(next.size());
  for (size_t i = 0; i < next.size(); ++i) {
    float centre[3], radius = 0;
    CullSphere(next[i].lamp, centre, &radius);
    order.push_back({Distance(camera, centre) - radius - (next[i].was_kept ? settings.keep_margin : 0.0f), i});
  }
  std::stable_sort(
      order.begin(), order.end(),
      [](const std::pair<float, size_t>& a, const std::pair<float, size_t>& b) { return a.first < b.first; });
  std::vector<Entry> sorted;
  sorted.reserve(next.size());
  for (const auto& [dist, idx] : order) sorted.push_back(next[idx]);
  next.swap(sorted);
  const size_t cap = std::min<size_t>(settings.max_kept, kMaxLamps);
  if (next.size() > cap) {
    stats_.over = static_cast<uint32_t>(next.size() - cap);
    // Past the cap: a lamp kept until now goes (build 47: fading out); a new one was never in the probes (lamps build
    // 5).
    for (auto it = next.begin() + static_cast<std::ptrdiff_t>(cap); it != next.end(); ++it)
      if (it->was_kept) go(*it);
    next.resize(cap);
  }
  // The lamps staying or coming: their light rises (build 47).
  for (Entry& e : next) e.fade = std::min(1.0f, e.fade + step);
  // A lamp given room only while the given list has it: the kept ones first, then those going; one going past
  // kMaxGiven goes at once.
  const size_t room_leaving = kMaxGiven - std::min<size_t>(kMaxGiven, next.size());
  if (leaving.size() > room_leaving) {
    for (size_t i = room_leaving; i < leaving.size(); ++i) gone_now.push_back(leaving[i]);
    leaving.resize(room_leaving);
  }
  // A new lamp kept: one lately gone is no longer gone. (A new lamp past the cap leaves a gone one's mark running.)
  for (const Entry& e : next)
    if (!e.was_kept)
      gone_.erase(std::remove_if(gone_.begin(), gone_.end(), [&](const Entry& g) { return SameLight(g.lamp, e.lamp); }),
                  gone_.end());
  entries_ = std::move(next);
  // The light the kept ones are given beside their own (Settings::lift), marked as a change of their colour is where
  // all their light is half as much again by it, or as much less.
  own_.clear();
  for (const Entry& e : entries_) own_.push_back(e.lamp);
  LiftsFor(own_, white_, lift_, &lifts_);
  for (size_t i = 0; i < entries_.size(); ++i) {
    Entry& e = entries_[i];
    const Lift was = e.lift;
    const bool late = late_white || (e.came == now && cuts_late(e.lamp));
    const int lift_cut = cut >= 0 ? cut : late ? settings.next_shot : -1;
    e.lift_in = late ? 1.0f : std::min(1.0f, e.lift_in + step);
    e.lift = lifts_[i];
    e.lift.times *= FadeShare(e.lift_in);
    if (std::fabs(std::log2((1 + e.lift.times) / (1 + e.lift_marked))) > 0.585f) {
      e.lift_marked = e.lift.times;
      e.mark_left = settings.mark_updates;
      tells(e);
      if (lift_cut >= 0 && e.cut != lift_cut) {
        e.cut = lift_cut;
        ++stats_.cut;
      }
    }
    if (lift_cut >= 0 && e.cut == lift_cut) cut_reaches(e.lamp, std::max(was.reach, e.lift.reach));
    if (!(e.lift.times > 0)) continue;
    ++stats_.lifted;
    const float own = e.lamp.FoundKey() == 0 ? 1.0f : 0.0f;
    stats_.strongest = std::max(stats_.strongest, Candela(e.lamp) * (own + e.lift.times));
  }
  stats_.white = white_;
  // The lamps gone: the earlier ones' marks run down, this update's start theirs.
  std::vector<Entry> gone;
  for (Entry g : gone_)
    if (g.mark_left > 1) {
      --g.mark_left;
      if (g.tell_left > 0) --g.tell_left;
      gone.push_back(g);
    }
  for (Entry g : gone_now) {  // (none with no marks: mark_updates 0)
    if (settings.mark_updates == 0) break;
    g.mark_left = settings.mark_updates;
    tells(g);
    gone.push_back(g);
  }
  gone_ = std::move(gone);
  lamps_.clear();
  before_.clear();
  // Each given lamp's place in the last update's list, both ways.
  const auto linked = [&](const Entry& e) {
    const bool was = e.prev_given_index < remap_.size();
    if (was) remap_[e.prev_given_index] = static_cast<uint32_t>(before_.size());
    before_.push_back(was ? e.prev_given_index : ~0u);
  };
  for (const Entry& e : entries_) {
    linked(e);
    lamps_.push_back(Given(e));
    stats_.marked += e.mark_left > 0;
    stats_.fading_in += e.fade < 1;
  }
  stats_.kept = static_cast<uint32_t>(lamps_.size());
  given_ = lamps_;
  for (const Entry& e : leaving) {
    linked(e);
    given_.push_back(Given(e));
    given_.back().marked |= FF7RT_LAMP_MARKED;
  }
  stats_.fading_out = static_cast<uint32_t>(leaving.size());
  // The lamps going stay in the list (entries_ after the kept ones), their fades running on next update.
  for (const Entry& e : leaving) entries_.push_back(e);
  for (const Entry& g : gone_) {
    if (given_.size() >= kMaxGiven) break;
    Lamp l = g.lamp;
    for (float& c : l.color) c = 0;
    if (g.lift.reach > 0) l.inv_radius = std::min(l.inv_radius, 1 / g.lift.reach);  // (as far as its light went)
    l.marked = ChangeMarks(g) | FF7RT_LAMP_NOT_DRAWN;
    before_.push_back(~0u);
    given_.push_back(l);
  }
  stats_.gone = static_cast<uint32_t>(gone_.size());
  for (const Lamp& l : given_) stats_.telling += (l.marked & FF7RT_LAMP_TELLS) != 0;
}

namespace {
// What a cell lists a lamp as, in this order.
enum Kind { kPlain, kOwnToo, kAddedAlone, kGone, kKinds };
struct Placed {
  float centre[3], r2;  // its cull sphere
  float own2;           // how far its own light goes, squared, where it has another beside it
  float added, soft;    // that one: its strength (cd), its source's size squared
  bool gone, broad;
  int first[3], last[3];  // the cells round its sphere
};
Kind KindOf(const Placed& p, float d2) {
  return p.gone ? kGone : !(p.added > 0) ? kPlain : d2 <= p.own2 ? kOwnToo : kAddedAlone;
}

struct GridHeader {
  float origin[3];
  float inv_cell;
  uint32_t dims[3];
  uint32_t entries_at;
};
static_assert(sizeof(GridHeader) * 2 == kGridHeaderBytes, "the grids' headers");

// One grid of cubic cells and its lists, after what `out` holds; its header at `header_at`, its places counted from
// `start`. False (and nothing written) where it would hold more than `max_entries`.
bool OneGrid(std::vector<Placed>& placed, const float lo[3], const uint32_t dims[3], float cell, uint32_t max_entries,
             size_t start, size_t header_at, std::vector<uint8_t>* out, GridStats* made) {
  constexpr uint32_t kMostCells = std::max(kGridMaxCells, kNearGridSide * kNearGridSide * kNearGridSide);
  static_assert(kGridMaxEntries < (FF7RT_LAMP_CELL_BROAD >> FF7RT_LAMP_CELL_OWN_SHIFT) &&
                kNearGridMaxEntries <= 0xFFFF);
  const uint32_t cells = dims[0] * dims[1] * dims[2];
  const float inv = 1.0f / cell;
  // Every cell that a lamp's sphere meets, with the square of how far the lamp is from the cell's box.
  const auto each_cell = [&](const Placed& p, auto&& take) {
    for (int z = p.first[2]; z <= p.last[2]; ++z) {
      const float zlo = lo[2] + z * cell, dz = p.centre[2] - std::clamp(p.centre[2], zlo, zlo + cell), dz2 = dz * dz;
      if (dz2 > p.r2) continue;
      for (int y = p.first[1]; y <= p.last[1]; ++y) {
        const float ylo = lo[1] + y * cell, dy = p.centre[1] - std::clamp(p.centre[1], ylo, ylo + cell);
        const float dyz2 = dz2 + dy * dy;
        if (dyz2 > p.r2) continue;
        const uint32_t row = (static_cast<uint32_t>(z) * dims[1] + y) * dims[0];
        for (int x = p.first[0]; x <= p.last[0]; ++x) {
          const float xlo = lo[0] + x * cell, dx = p.centre[0] - std::clamp(p.centre[0], xlo, xlo + cell);
          if (dyz2 + dx * dx <= p.r2) take(row + x, dyz2 + dx * dx);
        }
      }
    }
  };
  // A counting sort: the cells' counts first.
  uint16_t counts[kMostCells][kKinds];
  memset(counts, 0, cells * sizeof(counts[0]));
  size_t entries = 0;
  for (Placed& p : placed) {
    const float r = std::sqrt(p.r2);
    for (int a = 0; a < 3; ++a) {
      const int most = static_cast<int>(dims[a]) - 1;
      p.first[a] = std::clamp(static_cast<int>(std::floor((p.centre[a] - r - lo[a]) * inv)), 0, most);
      p.last[a] = std::clamp(static_cast<int>(std::floor((p.centre[a] + r - lo[a]) * inv)), 0, most);
    }
    each_cell(p, [&](uint32_t at, float d2) {
      ++counts[at][KindOf(p, d2)];
      ++entries;
    });
    if (entries > max_entries) return false;
  }
  const size_t table_at = out->size();
  out->resize(table_at + size_t{cells} * 8 + entries * 4);
  const GridHeader header = {
      {lo[0], lo[1], lo[2]}, inv, {dims[0], dims[1], dims[2]}, static_cast<uint32_t>(table_at - start) + cells * 8};
  memcpy(out->data() + header_at, &header, sizeof(header));
  uint32_t* table = reinterpret_cast<uint32_t*>(out->data() + table_at);
  uint32_t* list = table + size_t{cells} * 2;
  uint16_t write_at[kMostCells][kKinds];
  uint32_t next = 0;
  for (uint32_t k = 0; k < cells; ++k) {
    const uint16_t (&n)[kKinds] = counts[k];
    const uint32_t own = n[kPlain] + n[kOwnToo], lifted = n[kOwnToo] + n[kAddedAlone];
    const uint32_t gone = std::min<uint32_t>(n[kGone], FF7RT_LAMP_CELL_MOST_GONE);
    table[k * 2] = (own + lifted + gone != 0 ? next : 0) | own << FF7RT_LAMP_CELL_OWN_SHIFT;
    table[k * 2 + 1] = std::min<uint32_t>(n[kPlain], FF7RT_LAMP_CELL_MOST) |
                       std::min(lifted, FF7RT_LAMP_CELL_MOST) << FF7RT_LAMP_CELL_LIFTED_SHIFT |
                       gone << FF7RT_LAMP_CELL_GONE_SHIFT;
    for (int q = 0; q < kKinds; ++q) {
      write_at[k][q] = static_cast<uint16_t>(next);
      next += n[q];
    }
    made->most = std::max<uint32_t>(made->most, n[kPlain] + lifted + n[kGone]);
    made->most_own = std::max(made->most_own, own);
    made->most_lifted = std::max(made->most_lifted, lifted);
  }
  for (int a = 0; a < 3; ++a) made->dims[a] = dims[a];
  made->cell = cell;
  made->entries = static_cast<uint32_t>(entries);
  // How much light a lamp adds somewhere in the cell: as at the cell's nearest point, the nearer half of a large cell
  // taken together (at its very middle a lamp would be all that a cell of 3 m has).
  const float within = 0.3f * cell;
  std::vector<float> adds(made->most_lifted != 0 ? entries : 0);
  for (uint32_t i = 0; i < placed.size(); ++i) {
    const Placed& p = placed[i];
    each_cell(p, [&](uint32_t at, float d2) {
      const Kind as = KindOf(p, d2);
      const uint32_t entry = write_at[at][as]++;
      list[entry] = i;
      if (p.broad && (as == kPlain || as == kOwnToo)) table[at * 2] |= FF7RT_LAMP_CELL_BROAD;
      if (as != kOwnToo && as != kAddedAlone) return;
      const float x = d2 / p.r2, window = 1 - x * x;
      adds[entry] = p.added * window * window / (d2 + p.soft + within * within);
    });
  }
  if (made->most_lifted == 0) return true;
  for (uint32_t k = 0; k < cells; ++k) {
    const uint32_t lifted = counts[k][kOwnToo] + counts[k][kAddedAlone];
    if (lifted == 0) continue;
    const uint32_t first = write_at[k][kOwnToo] - counts[k][kOwnToo];
    float all = 0;
    for (uint32_t j = 0; j < lifted; ++j) all += adds[first + j];
    // (A step at the least for each: none that lights the cell is never drawn.)
    const float steps = all > 0 ? static_cast<float>(65535 - lifted) / all : 0;
    uint32_t sum = 0;
    for (uint32_t j = 0; j < lifted; ++j) {
      sum = std::min(sum + 1 + static_cast<uint32_t>(adds[first + j] * steps), 65535 - (lifted - 1 - j));
      list[first + j] |= (j + 1 == lifted ? 65535u : sum) << 16;
    }
  }
  return true;
}
}  // namespace

void BuildGrid(const Lamp* lamps, uint32_t count, std::vector<uint8_t>* out, GridStats* stats, const float* eye) {
  const size_t start = out->size();
  out->resize(start + kGridHeaderBytes, 0);
  GridStats made;
  if (stats != nullptr) *stats = made;
  if (lamps == nullptr || count == 0) return;
  std::vector<Placed> placed(count);
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  for (uint32_t i = 0; i < count; ++i) {
    const Lamp& l = lamps[i];
    Placed& p = placed[i];
    float r;
    CullSphere(l, p.centre, &r);
    p.r2 = r * r;
    p.gone = !(l.color[0] > 0 || l.color[1] > 0 || l.color[2] > 0);
    // A moving pool of light on the scale of a room can dominate the next bounce. Spend extra samples
    // while it changes. A metre or more in radius, at least a tenth of its reach and bright enough for
    // a lux at that distance before the game's falloff. This changes only the sample budget.
    p.broad = (l.marked & (FF7RT_LAMP_TELLS | FF7RT_LAMP_NOT_DRAWN)) == FF7RT_LAMP_TELLS && l.source_radius >= 100 &&
              l.source_radius * l.inv_radius >= 0.1f && Candela(l) * 1e4f * l.inv_radius * l.inv_radius >= 1;
    const bool lifted = !(l.spot_cos > -2) && l.spot_scale > 0;
    // No own light means no cell, including the one containing the source (d2 == 0).
    p.own2 = !lifted ? p.r2 : l.direction[0] > 0 ? 1 / (l.direction[0] * l.direction[0]) : -1;
    p.added = lifted ? l.spot_scale * Candela(l) : 0;
    p.soft = lifted ? l.direction[1] : 0;
    for (int a = 0; a < 3; ++a) {
      lo[a] = std::min(lo[a], p.centre[a] - r);
      hi[a] = std::max(hi[a], p.centre[a] + r);
    }
  }
  // The wide grid's cell: the cube root of the box's volume over the cells allowed, at least kGridMinCell, grown until
  // the cells along each axis multiply to at most kGridMaxCells, then 1.25 times while the entries are past
  // kGridMaxEntries (build 45).
  float extent[3];
  for (int a = 0; a < 3; ++a) extent[a] = std::max(hi[a] - lo[a], 1.0f);
  float cell = std::max(kGridMinCell, std::cbrt(extent[0] * extent[1] * extent[2] / kGridMaxCells));
  for (;;) {
    uint32_t dims[3];
    for (;;) {
      uint64_t n = 1;
      for (int a = 0; a < 3; ++a) {
        dims[a] = std::max(1u, static_cast<uint32_t>(std::ceil(extent[a] / cell)));
        n *= dims[a];
      }
      if (n <= kGridMaxCells) break;
      cell *= 1.05f;
    }
    if (OneGrid(placed, lo, dims, cell, kGridMaxEntries, start, start, out, &made)) break;
    // Every lamp in one cell is past the entries: the headers alone, every lamp tested.
    if (dims[0] * dims[1] * dims[2] == 1) return;
    cell *= 1.25f;
    ++made.coarsened;
  }
  // The near one: its cells stand still in the world while the camera moves, so that a place's list does not change
  // with every step. None where they are no finer than the wide one's. Fewer cells a side where its lists would not
  // fit: in the ship's hall in play, with 923 lamps known by then, 20 a side were past them all the time.
  if (eye == nullptr || !(made.cell > kNearGridCell * 1.25f)) {
    if (stats != nullptr) *stats = made;
    return;
  }
  for (uint32_t side = kNearGridSide; side >= 8; side -= 4) {
    const uint32_t dims[3] = {side, side, side};
    float near_lo[3];
    for (int a = 0; a < 3; ++a)
      near_lo[a] = (std::floor(eye[a] / kNearGridCell + 0.5f) - static_cast<float>(side / 2)) * kNearGridCell;
    GridStats close;
    if (!OneGrid(placed, near_lo, dims, kNearGridCell, kNearGridMaxEntries, start, start + sizeof(GridHeader), out,
                 &close))
      continue;
    made.near_side = side;
    made.near_entries = close.entries;
    made.near_own = close.most_own;
    made.near_lifted = close.most_lifted;
    break;
  }
  if (stats != nullptr) *stats = made;
}

}  // namespace ff7rt::lamps
