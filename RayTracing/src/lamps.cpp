// SPDX-License-Identifier: MIT

#include "lamps.hpp"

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

// Whether a lamp gives another light: more than half of what it gives or gave is new or gone. (A flame's flicker is
// less: from one frame of a cut to the next the lamps of Kalm's inn moved by a tenth, 2026-12-25.)
bool OtherLight(const Lamp& before, const Lamp& now) {
  constexpr float kWeights[3] = {0.2126f, 0.7152f, 0.0722f};
  float change = 0, was = 0, is = 0;
  for (int i = 0; i < 3; ++i) {
    change += kWeights[i] * std::fabs(now.color[i] - before.color[i]);
    was += kWeights[i] * before.color[i];
    is += kWeights[i] * now.color[i];
  }
  return change > 0.5f * std::max(was, is);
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
  if (lamp.GlowKey() == 0) {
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
  if (a.GlowKey() != b.GlowKey()) return false;
  const float dx = a.position[0] - b.position[0];
  if (std::fabs(dx) > 1.0f) return false;
  const float dy = a.position[1] - b.position[1];
  if (std::fabs(dy) > 1.0f) return false;
  const float dz = a.position[2] - b.position[2];
  if (std::fabs(dz) > 1.0f) return false;
  return dx * dx + dy * dy + dz * dz <= 1.0f &&
         (a.GlowKey() != 0 || std::fabs(a.inv_radius - b.inv_radius) <= 0.001f * std::max(a.inv_radius, b.inv_radius));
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
  pending_.clear();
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

// Whether the game draws two lamps alike, as far as what they light goes.
static bool Alike(const Lamp& a, const Lamp& b) {
  const auto near = [](float x, float y) { return std::fabs(x - y) <= 0.002f * std::max(std::fabs(x), std::fabs(y)); };
  for (int i = 0; i < 3; ++i)
    if (std::fabs(a.position[i] - b.position[i]) > 0.1f || !near(a.color[i], b.color[i]) ||
        std::fabs(a.direction[i] - b.direction[i]) > 0.0002f)
      return false;
  return near(a.inv_radius, b.inv_radius) && near(a.source_radius, b.source_radius) && near(a.spot_cos, b.spot_cos) &&
         near(a.spot_scale, b.spot_scale) && a.key == b.key && a.extra == b.extra;
}

// The marks of a recent change (lamp_marks.h), and of the cut that made it.
uint32_t KeptList::ChangeMarks(const Entry& e) {
  if (e.mark_left == 0) return 0;
  const uint32_t cut = e.cut < 0 ? 0 : FF7RT_LAMP_CUT | (static_cast<uint32_t>(e.cut) & 255u) << FF7RT_LAMP_SHOT_SHIFT;
  return FF7RT_LAMP_MARKED | cut;
}

// An entry as the shaders read it: its colour times its fade, its marks beside it (lamp_marks.h).
Lamp KeptList::Given(const Entry& e) const {
  Lamp l = e.lamp;
  float share = FadeShare(e.fade);
  l.marked = ChangeMarks(e) | (e.steady ? FF7RT_LAMP_STEADY : 0u) | (e.drawn ? 0u : FF7RT_LAMP_NOT_DRAWN);
  if (e.drawn && share < 1) {
    // The direct light divides by the share: held as exactly as the mark holds it, and never nothing.
    const long held = std::clamp(std::lround(share * FF7RT_LAMP_SHARE_WHOLE), 1l, FF7RT_LAMP_SHARE_WHOLE - 1l);
    share = static_cast<float>(held) / FF7RT_LAMP_SHARE_WHOLE;
    l.marked |= static_cast<uint32_t>(held) << FF7RT_LAMP_SHARE_SHIFT;
  }
  for (float& c : l.color) c *= share;
  if (e.lift.times > 0) {
    GiveLift(e.lift, lift_, &l);
    // (That light may reach into the view where the lamp's own ends before it and the game does not draw it.)
    if (!e.leaving) l.marked &= ~static_cast<uint32_t>(FF7RT_LAMP_NOT_DRAWN);
  }
  return l;
}

bool KeptList::SeeWhite(const Settings& settings, double dt, bool new_view) {
  white_late_ = new_view ? settings.white_late : white_late_ - (white_late_ > 0);
  if (!(settings.white > 0) || !std::isfinite(settings.white)) return false;
  const float last = std::exchange(white_, settings.white);
  if (!(last > 0) || new_view) return false;
  if (white_late_ > 0) return std::fabs(std::log2(white_ / last)) > 0.2f;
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
  // Each entry's lamp drawn now (drawn.size(): none): the same light, in the entries' order; then, following
  // (Settings::follow), the nearest within a move's reach, the nearest pairs first.
  const auto distance2 = [](const Lamp& a, const Lamp& b) {
    const float dx = a.position[0] - b.position[0], dy = a.position[1] - b.position[1],
                dz = a.position[2] - b.position[2];
    return dx * dx + dy * dy + dz * dz;
  };
  // Pairs of `from` (their match[] none) and drawn lamps not matched that `near(from, drawn, d2)` takes, nearest first.
  const auto pair_up = [&](const std::vector<Entry>& from, std::vector<size_t>* match, auto near) {
    std::vector<std::tuple<float, size_t, size_t>> pairs;
    for (size_t k = 0; k < from.size(); ++k) {
      if ((*match)[k] != drawn.size()) continue;
      for (size_t i = 0; i < drawn.size(); ++i) {
        if (matched[i]) continue;
        const float d2 = distance2(from[k].lamp, drawn[i]);
        if (near(from[k], drawn[i], d2)) pairs.emplace_back(d2, k, i);
      }
    }
    std::sort(pairs.begin(), pairs.end());
    for (const auto& [d2, k, i] : pairs) {
      if ((*match)[k] != drawn.size() || matched[i]) continue;
      (*match)[k] = i;
      matched[i] = 1;
    }
  };
  const auto within_near = [&](const Entry& e, const Lamp& l, float d2) {
    const float reach =
        std::max(settings.follow_near, settings.follow_share * std::max(e.lamp.source_radius, l.source_radius));
    return d2 <= reach * reach;
  };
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
  // A game lamp that moved, or whose reach changed (Settings::move_near): the nearest of its kind.
  const auto moved_near = [&](const Entry& e, const Lamp& l, float d2) {
    return e.drawn && d2 <= settings.move_near * settings.move_near && (e.lamp.spot_cos > -2) == (l.spot_cos > -2) &&
           std::fabs(e.lamp.source_radius - l.source_radius) <= 1 + 0.1f * e.lamp.source_radius &&
           l.inv_radius < 2 * e.lamp.inv_radius && e.lamp.inv_radius < 2 * l.inv_radius && surely_in_view(e.lamp);
  };
  if (settings.follow) pair_up(entries_, &match, within_near);
  else if (settings.move_near > 0 && !new_view) pair_up(entries_, &match, moved_near);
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
  // A lamp starts going: marked, its fade falling from this update (at once with fade_seconds 0).
  const auto go = [&](Entry e) {
    e.leaving = true;
    e.mark_left = settings.mark_updates;
    with_cut(e, e.lamp);
    e.fade -= step;
    if (e.fade > 0) leaving.push_back(e);
    else gone_now.push_back(e);
  };
  for (size_t k = 0; k < entries_.size(); ++k) {
    Entry e = entries_[k];
    if (e.mark_left > 0) --e.mark_left;
    if (e.mark_left == 0) e.cut = -1;
    const bool was_drawn = e.drawn;
    e.drawn = e.steady = false;
    const size_t m = match[k];
    if (m < drawn.size()) {  // drawn again: the game's values of this frame, marked anew if its colour moved
      // Build 47: one going comes back from where its fade is, marked (its light changes again); its fade rises below,
      // once the cap has had its say (one drawn past the cap goes on falling, never stuck half-way).
      const bool same = SameLight(e.lamp, drawn[m]);
      const bool changed =
          e.leaving || ColourChanged(e.lamp, drawn[m], settings.colour_change) || (!settings.follow && !same);
      // (One going that the view has turned back to: there at once, as a new one.)
      const float fade = e.leaving && entered(drawn[m]) ? 1.0f : e.fade;
      Entry kept = e;
      if (!same) {  // followed (Settings::follow, move_near)
        kept.moved = now;
        ++stats_.followed;
      }
      kept.drawn = true;
      kept.steady = was_drawn && Alike(e.lamp, drawn[m]);
      kept.shots += e.last_shot != shot_;
      kept.last_shot = shot_;
      kept.lamp = drawn[m];
      kept.last_drawn = now;
      kept.missed = 0;
      kept.mark_left = changed ? settings.mark_updates : e.mark_left;
      if (e.leaving || !same || OtherLight(e.lamp, drawn[m])) with_cut(kept, e.lamp);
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
    // (Following: a light long still is kept whatever the view; one that came or moved lately goes as a lamp does.)
    // An in-view lamp absent across a cut belonged to the previous shot.
    // Its replacement arrives at full power, so even one frame of grace
    // doubles key lights. Keep the grace period during normal motion and
    // keep out-of-view lamps for bounce and reflection rays in either case.
    const uint32_t missed_frames = !settings.follow ? (new_view ? 1u : settings.missed_frames)
                                   : now - std::max(e.came, e.moved) < settings.settle_seconds ? settings.settle_missed
                                                                                               : 0xFFFFFFFFu;
    if (surely_in_view(e.lamp)) {
      if (++e.missed >= missed_frames) {  // the view surely holds it and the game no longer draws it
        ++stats_.dropped_in_view;
        go(e);
        continue;
      }
    } else {
      e.missed = 0;
      // The last shot's own (Settings::studio_radius).
      if (new_shot && !settings.follow &&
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
  // ... once found confirm_updates times in a row (Settings::confirm_updates): the pending ones found again (the
  // same light, or following the nearest within a move's reach), the rest dropped; a lamp found anew is pending.
  const auto come = [&](Entry e) {
    ++stats_.came;
    stats_.came_at_once += e.at_once;
    e.last_drawn = now;
    e.missed = 0;
    e.mark_left = settings.mark_updates;
    e.cut = -1;
    with_cut(e, e.lamp);
    e.was_kept = false;
    e.fade = e.at_once ? 1.0f : 0.0f;
    e.leaving = false;
    e.drawn = true;
    e.last_shot = shot_;
    e.prev_given_index = ~0u;
    e.came = now;
    next.push_back(e);
  };
  std::vector<size_t> pending_match(pending_.size(), drawn.size());
  for (size_t k = 0; k < pending_.size(); ++k) {
    const size_t i = find_draw(pending_[k].lamp, matched.data());
    pending_match[k] = i;
    if (i < drawn.size()) matched[i] = 1;
  }
  if (settings.follow) pair_up(pending_, &pending_match, within_near);
  std::vector<Entry> pending;
  for (size_t k = 0; k < pending_.size(); ++k) {
    if (pending_match[k] == drawn.size()) continue;  // not found in a row: never kept
    Entry e = pending_[k];
    e.lamp = drawn[pending_match[k]];
    if (++e.seen >= settings.confirm_updates) come(e);
    else pending.push_back(e);
  }
  for (size_t i = 0; i < drawn.size(); ++i) {
    if (matched[i]) continue;
    Entry e{drawn[i], now, 0, settings.mark_updates, false, 0.0f, false, ~0u};
    e.seen = 1;
    e.at_once = entered(drawn[i]);
    if (e.seen >= settings.confirm_updates) come(e);
    else pending.push_back(e);
  }
  pending_ = std::move(pending);
  stats_.pending = static_cast<uint32_t>(pending_.size());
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
  const int lift_cut = cut >= 0 ? cut : late_white ? settings.next_shot : -1;
  for (size_t i = 0; i < entries_.size(); ++i) {
    Entry& e = entries_[i];
    const Lift was = e.lift;
    e.lift_in = late_white ? 1.0f : std::min(1.0f, e.lift_in + step);
    e.lift = {lifts_[i].times * FadeShare(e.lift_in), lifts_[i].reach};
    e.steady = e.steady && e.lift.times == was.times && e.lift.reach == was.reach;
    if (std::fabs(std::log2((1 + e.lift.times) / (1 + e.lift_marked))) > 0.585f) {
      e.lift_marked = e.lift.times;
      e.mark_left = settings.mark_updates;
      if (lift_cut >= 0 && e.cut != lift_cut) {
        e.cut = lift_cut;
        ++stats_.cut;
      }
    }
    if (lift_cut >= 0 && e.cut == lift_cut) cut_reaches(e.lamp, std::max(was.reach, e.lift.reach));
    if (!(e.lift.times > 0)) continue;
    ++stats_.lifted;
    stats_.strongest = std::max(stats_.strongest, Candela(e.lamp) * (1 + e.lift.times));
  }
  stats_.white = white_;
  // The lamps gone: the earlier ones' marks run down, this update's start theirs.
  std::vector<Entry> gone;
  for (Entry g : gone_)
    if (g.mark_left > 1) {
      --g.mark_left;
      gone.push_back(g);
    }
  for (Entry g : gone_now) {  // (none with no marks: mark_updates 0)
    if (settings.mark_updates == 0) break;
    g.mark_left = settings.mark_updates;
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
}

void BuildGrid(const Lamp* lamps, uint32_t count, std::vector<uint8_t>* out, GridStats* stats) {
  const size_t start = out->size();
  out->resize(start + kGridHeaderBytes, 0);
  GridStats made;
  if (stats != nullptr) *stats = made;
  if (lamps == nullptr || count == 0) return;
  // What a cell lists a lamp as, in this order.
  enum Kind { kPlain, kOwnToo, kAddedAlone, kGone, kKinds };
  struct Placed {
    float centre[3], r2;  // its cull sphere
    float own2;           // how far its own light goes, squared, where it has another beside it
    float added, soft;    // that one: its strength (cd), its source's size squared
    bool gone;
    int first[3], last[3];  // the cells round its sphere
  };
  std::vector<Placed> placed(count);
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  for (uint32_t i = 0; i < count; ++i) {
    const Lamp& l = lamps[i];
    Placed& p = placed[i];
    float r;
    CullSphere(l, p.centre, &r);
    p.r2 = r * r;
    p.gone = !(l.color[0] > 0 || l.color[1] > 0 || l.color[2] > 0);
    const bool lifted = !(l.spot_cos > -2) && l.spot_scale > 0;
    p.own2 = lifted ? 1 / (l.direction[0] * l.direction[0]) : p.r2;
    p.added = lifted ? l.spot_scale * Candela(l) : 0;
    p.soft = lifted ? l.direction[1] : 0;
    for (int a = 0; a < 3; ++a) {
      lo[a] = std::min(lo[a], p.centre[a] - r);
      hi[a] = std::max(hi[a], p.centre[a] + r);
    }
  }
  // The cell: the cube root of the box's volume over the cells allowed, at least kGridMinCell, grown until the cells
  // along each axis multiply to at most kGridMaxCells.
  float extent[3];
  for (int a = 0; a < 3; ++a) extent[a] = std::max(hi[a] - lo[a], 1.0f);
  float cell = std::max(kGridMinCell, std::cbrt(extent[0] * extent[1] * extent[2] / kGridMaxCells));
  uint32_t dims[3], cells = 0;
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
  const auto kind = [](const Placed& p, float d2) {
    return p.gone ? kGone : !(p.added > 0) ? kPlain : d2 <= p.own2 ? kOwnToo : kAddedAlone;
  };
  // A counting sort into `out`: the cells' counts first, at cells grown 1.25 times while the entries are past
  // kGridMaxEntries (build 45).
  static_assert(kGridMaxEntries <= 0xFFFF);
  uint16_t counts[kGridMaxCells][kKinds];
  size_t entries = 0;
  for (;;) {
    for (;;) {
      uint64_t n = 1;
      for (int a = 0; a < 3; ++a) {
        dims[a] = std::max(1u, static_cast<uint32_t>(std::ceil(extent[a] / cell)));
        n *= dims[a];
      }
      if (n <= kGridMaxCells) break;
      cell *= 1.05f;
    }
    cells = dims[0] * dims[1] * dims[2];
    const float inv = 1.0f / cell;
    memset(counts, 0, cells * sizeof(counts[0]));
    entries = 0;
    for (uint32_t i = 0; i < count && entries <= kGridMaxEntries; ++i) {
      Placed& p = placed[i];
      const float r = std::sqrt(p.r2);
      for (int a = 0; a < 3; ++a) {
        const int most = static_cast<int>(dims[a]) - 1;
        p.first[a] = std::clamp(static_cast<int>(std::floor((p.centre[a] - r - lo[a]) * inv)), 0, most);
        p.last[a] = std::clamp(static_cast<int>(std::floor((p.centre[a] + r - lo[a]) * inv)), 0, most);
      }
      each_cell(p, [&](uint32_t at, float d2) {
        ++counts[at][kind(p, d2)];
        ++entries;
      });
    }
    if (entries <= kGridMaxEntries) break;
    if (cells == 1) return;  // every lamp in one cell is past the entries: the header alone, every lamp tested
    cell *= 1.25f;
    ++made.coarsened;
  }
  const float inv_cell = 1.0f / cell;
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
  uint16_t write_at[kGridMaxCells][kKinds];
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
    made.most = std::max<uint32_t>(made.most, n[kPlain] + lifted + n[kGone]);
    made.most_own = std::max(made.most_own, own);
    made.most_lifted = std::max(made.most_lifted, lifted);
  }
  for (int a = 0; a < 3; ++a) made.dims[a] = dims[a];
  made.cell = cell;
  made.entries = static_cast<uint32_t>(entries);
  if (stats != nullptr) *stats = made;
  // How much light a lamp adds somewhere in the cell: as at the cell's nearest point, the nearer half of a large cell
  // taken together (at its very middle a lamp would be all that a cell of 3 m has).
  const float within = 0.3f * cell;
  std::vector<float> adds(made.most_lifted != 0 ? entries : 0);
  for (uint32_t i = 0; i < count; ++i) {
    const Placed& p = placed[i];
    each_cell(p, [&](uint32_t at, float d2) {
      const Kind as = kind(p, d2);
      const uint32_t entry = write_at[at][as]++;
      list[entry] = i;
      if (as != kOwnToo && as != kAddedAlone) return;
      const float x = d2 / p.r2, window = 1 - x * x;
      adds[entry] = p.added * window * window / (d2 + p.soft + within * within);
    });
  }
  if (made.most_lifted == 0) return;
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
}

}  // namespace ff7rt::lamps
