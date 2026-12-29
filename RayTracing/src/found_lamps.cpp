// SPDX-License-Identifier: MIT

#include "found_lamps.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "lamp_scan.h"

namespace ff7rt::lamp_scan {
namespace {

// Where a lamp's own light ends (cm): at its glass, which the picture shows as bright as it is. All that it gives the
// room is what lamp_lift.hpp makes of it.
constexpr float kOwnReach = 10;

float Luminance(const float c[3]) {
  return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

float Distance2(const float a[3], const float b[3]) {
  const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
  return x * x + y * y + z * z;
}

float Length(const float v[3]) {
  return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

}  // namespace

// The cells of one lamp.
struct FoundLamps::Sum {
  float seed[3] = {};
  double place[3] = {}, square = 0, facing[3] = {}, cd[3] = {}, area = 0, lum = 0;
  void Add(const Cell& c) {
    const double l = Luminance(c.cd);
    for (int k = 0; k < 3; ++k) {
      // (From the seed: the world's own numbers leave a float no millimetres.)
      const double at = double{c.place[k]} - seed[k];
      place[k] += l * at;
      square += l * at * at;
      facing[k] += c.facing[k];
      cd[k] += c.cd[k];
    }
    area += c.area;
    lum += l;
  }
  void Add(const Sum& b) {
    double off[3], square_b = b.square;
    for (int k = 0; k < 3; ++k) {
      off[k] = double{b.seed[k]} - seed[k];
      square_b += 2 * off[k] * b.place[k] + off[k] * off[k] * b.lum;
      place[k] += b.place[k] + off[k] * b.lum;
      facing[k] += b.facing[k];
      cd[k] += b.cd[k];
    }
    square += square_b;
    area += b.area;
    lum += b.lum;
  }
  void Middle(float at[3]) const {
    for (int k = 0; k < 3; ++k) at[k] = static_cast<float>(seed[k] + place[k] / lum);
  }
  // How far round their middle they lie (cm).
  float Spread() const {
    double mean = 0;
    for (const double p : place) mean += p / lum * (p / lum);
    return static_cast<float>(std::sqrt(std::max(0.0, square / lum - mean)));
  }
};

FoundLamps::Entry* FoundLamps::Add() {
  Entry e;
  e.id = next_id_;
  next_id_ = next_id_ % (FF7RT_PATTERN_BIT - 1) + 1;
  entries_.push_back(e);
  return &entries_.back();
}

bool FoundLamps::See(Entry* e, const Sum& sum, uint32_t seen, const Scan& scan, const Settings& s) {
  const bool lit = sum.lum > 0;
  e->in_picture = lit;
  float at[3] = {}, facing[3] = {}, cd[3] = {};
  if (lit) {
    sum.Middle(at);
    for (int k = 0; k < 3; ++k) {
      facing[k] = static_cast<float>(sum.facing[k] / sum.lum);
      cd[k] = static_cast<float>(sum.cd[k]);
    }
  }
  const auto mean = [](float* m, const float* now, float share) {
    for (int k = 0; k < 3; ++k) m[k] += (now[k] - m[k]) * share;
  };
  if (!e->counts) {
    if (!lit) {
      ++e->missed;
      e->still = 0;
      return false;
    }
    e->missed = 0;
    e->last_lit = scan.seconds;
    const float slack =
        s.still + s.still_far * std::sqrt(Distance2(at, scan.camera)) + s.still_size * std::max(e->spread, 0.0f);
    if (e->still > 0 && Distance2(at, e->place) > slack * slack) e->still = 0;
    // (The mean of the scans in which it stood still.)
    const float share = 1.0f / static_cast<float>(++e->still);
    mean(e->place, at, share);
    mean(e->facing, facing, share);
    mean(e->cd, cd, share);
    e->area += (static_cast<float>(sum.area) - e->area) * share;
    e->spread += (sum.Spread() - e->spread) * share;
    const uint32_t need = since_cut_ < s.new_shot ? s.at_a_cut : s.still_scans;
    if (e->still < need || !(Luminance(e->cd) >= s.least)) return false;
    e->counts = true;
    e->means = e->still;
    e->placed_cd = Luminance(e->cd);
    memcpy(e->seen_cd, e->cd, sizeof(e->seen_cd));
    memcpy(e->goes_to, e->place, sizeof(e->goes_to));
    return true;
  }
  const float own = Luminance(e->cd), now = static_cast<float>(sum.lum);
  const float d = std::sqrt(Distance2(e->place, scan.camera));
  // Out. (Told only where the scan would have found it lit: a sheet shows nothing to who stands behind it.)
  const float shows = e->area > 0 ? own / e->area : 0;
  e->in_picture = now > 0.1f * own;
  if (e->in_picture) {
    e->last_lit = scan.seconds;
    e->dark = 0;
    e->copy = false;
  } else if (2 * seen >= FF7RT_SCAN_POINTS && d < 0.9f * scan.farthest && shows > 1.5f * scan.least) {
    float toward = 0;
    for (int k = 0; k < 3; ++k) toward += e->facing[k] * (scan.camera[k] - e->place[k]);
    if (Length(e->facing) < 0.75f || toward > 0.35f * d * Length(e->facing)) ++e->dark;
  }
  // How strong it is, from the scans that saw all of it. A sheet shows less from the side: as much less as it is seen
  // narrower, and from too far aside nothing is learned.
  const float flat = std::clamp((Length(facing) - 0.75f) / 0.2f, 0.0f, 1.0f);
  float aside = 1;
  if (flat > 0) {
    float toward = 0;
    for (int k = 0; k < 3; ++k) toward += facing[k] * (scan.camera[k] - at[k]);
    aside = 1 + flat * (toward / std::max(Length(facing) * std::sqrt(Distance2(scan.camera, at)), 1e-3f) - 1);
  }
  const bool whole = 8 * seen >= 7 * FF7RT_SCAN_POINTS && lit && aside > 0.35f;
  if (whole) {
    for (float& c : cd) c /= aside;
    e->means = std::min(e->means + 1, s.mean_scans);
    const float share = 1.0f / static_cast<float>(e->means);
    mean(e->seen_cd, cd, share);
    e->area += (static_cast<float>(sum.area) / aside - e->area) * share;
  }
  const float other = Luminance(e->seen_cd) / std::max(own, 1e-6f);
  if (std::fabs(std::log(std::max(other, 1e-6f))) > std::log1p(s.other)) e->follows = true;
  if (e->follows) {
    mean(e->cd, e->seen_cd, 0.05f);
    e->follows = std::fabs(other - 1) > 0.01f;
    // It was found with a part of it out of sight: its middle is elsewhere.
    if (whole && Luminance(e->cd) > 1.5f * e->placed_cd) {
      memcpy(e->goes_to, at, sizeof(e->goes_to));
      e->placed_cd = Luminance(e->cd);
      e->spread = sum.Spread();
    }
  }
  // (By less than the kept list calls another lamp: lamps::SameLight.)
  const float way = std::sqrt(Distance2(e->goes_to, e->place));
  for (int k = 0; k < 3; ++k)
    e->place[k] += (e->goes_to[k] - e->place[k]) * std::min(1.0f, 0.8f / std::max(way, 1e-3f));
  return false;
}

void FoundLamps::TakeCopies(const Scan& scan, const Settings& s) {
  const auto it =
      std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.id == scan.asked && e.counts; });
  if (!s.copies || scan.asked == 0 || it == entries_.end() || it->alone) return;
  if (scan.all_copies > FF7RT_SCAN_MOST_COPIES) it->share *= 0.7f;
  else if (3 * scan.all_copies < FF7RT_SCAN_MOST_COPIES) it->share = std::min(1.0f, it->share * 1.2f);
  const Entry one = *it;  // (the list grows)
  for (const Copy& c : scan.copies) {
    const auto near_it = [&](const auto& e) { return Distance2(e.place, c.place) <= s.together * s.together; };
    if (const auto there = std::find_if(entries_.begin(), entries_.end(), near_it); there != entries_.end()) {
      // (Known. While it is not seen it goes by the one asked about last.)
      if (there->copy) {
        there->last_lit = scan.seconds;
        there->from = one.id;
        there->area = one.area;
        memcpy(there->seen_cd, one.cd, sizeof(there->seen_cd));
      }
      continue;
    }
    if (const auto dark = std::find_if(out_.begin(), out_.end(), near_it); dark != out_.end()) {
      dark->since = scan.seconds;
      continue;
    }
    if (entries_.size() >= size_t{2} * s.most) break;
    Entry* e = Add();
    e->counts = e->copy = true;
    e->from = one.id;
    memcpy(e->place, c.place, sizeof(e->place));
    memcpy(e->goes_to, c.place, sizeof(e->goes_to));
    memcpy(e->facing, c.facing, sizeof(e->facing));
    memcpy(e->cd, one.cd, sizeof(e->cd));
    memcpy(e->seen_cd, one.cd, sizeof(e->seen_cd));
    e->area = one.area;
    e->spread = one.spread;
    e->placed_cd = Luminance(one.cd);
    e->last_lit = scan.seconds;
  }
}

void FoundLamps::Take(const Scan& scan, const Settings& s) {
  since_cut_ = scan.cut ? 0 : since_cut_ + (since_cut_ != ~0u);
  now_ = scan.seconds;
  // The strongest cells first, so many of them that this costs a game's thread nothing to speak of.
  constexpr size_t kMostCells = 512;
  std::vector<uint32_t> order(scan.cells.size());
  for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
    const float x = Luminance(scan.cells[a].cd), y = Luminance(scan.cells[b].cd);
    return x != y ? x > y : a < b;
  });
  const bool all = order.size() <= kMostCells;
  if (!all) order.resize(kMostCells);
  // Each cell to the nearest lamp there is, else to one begun at a stronger cell.
  const size_t known = entries_.size();
  std::vector<Sum> sums(known);
  for (size_t i = 0; i < known; ++i) memcpy(sums[i].seed, entries_[i].place, sizeof(sums[i].seed));
  for (const uint32_t c : order) {
    const Cell& cell = scan.cells[c];
    if (!(Luminance(cell.cd) > 0)) continue;
    size_t nearest = sums.size();
    float least = s.together * s.together;
    const auto look_from = [&](size_t from, size_t to) {
      for (size_t i = from; i < to; ++i)
        if (const float d2 = Distance2(sums[i].seed, cell.place); d2 <= least) least = d2, nearest = i;
    };
    look_from(0, known);
    if (nearest == sums.size()) look_from(known, sums.size());
    if (nearest == sums.size()) {
      if (sums.size() >= size_t{2} * s.most) continue;
      sums.emplace_back();
      memcpy(sums.back().seed, cell.place, sizeof(cell.place));
    }
    sums[nearest].Add(cell);
  }
  // (One begun at a chandelier's edge does not reach across it: those whose middles are near each other are one.)
  for (size_t i = known; i < sums.size(); ++i)
    for (size_t j = i + 1; j < sums.size();) {
      float a[3], b[3];
      sums[i].Middle(a);
      sums[j].Middle(b);
      if (Distance2(a, b) > s.together * s.together) {
        ++j;
        continue;
      }
      sums[i].Add(sums[j]);
      sums.erase(sums.begin() + static_cast<ptrdiff_t>(j));
      j = i + 1;
    }
  for (size_t i = known; i < sums.size(); ++i) Add();
  const auto lit_again = [&](const Entry& e) {
    std::erase_if(out_, [&](const Out& o) { return Distance2(o.place, e.place) <= s.together * s.together; });
  };
  for (size_t i = 0; i < entries_.size(); ++i) {
    Entry& e = entries_[i];
    uint32_t seen = 0;
    if (e.counts && (all || sums[i].lum > 0))
      if (const auto it = std::find(scan.ids.begin(), scan.ids.end(), e.id); it != scan.ids.end())
        if (const size_t at = static_cast<size_t>(it - scan.ids.begin()); at < scan.seen.size()) seen = scan.seen[at];
    if (See(&e, sums[i], seen, scan, s)) lit_again(e);
  }
  TakeCopies(scan, s);
  std::erase_if(out_, [&](const Out& o) { return scan.seconds - o.since > s.keep_seconds; });
  std::vector<uint32_t> no_kind;  // whose mesh is no lamp's: one of its copies is dark
  std::erase_if(entries_, [&](const Entry& e) {
    if (!e.counts) return e.missed > 2;
    const bool out = e.dark >= s.dark_scans;
    if (out && out_.size() < s.most) out_.push_back({{e.place[0], e.place[1], e.place[2]}, scan.seconds});
    if (out && e.copy) no_kind.push_back(e.from);
    return out || scan.seconds - e.last_lit > s.keep_seconds || Distance2(e.place, scan.camera) > s.reach * s.reach;
  });
  for (const uint32_t id : no_kind) {
    std::erase_if(entries_, [&](const Entry& e) { return e.copy && e.from == id; });
    for (Entry& e : entries_) e.alone |= e.id == id;
  }
  // No more than can be looked at: those that bring the camera's place the most light.
  if (entries_.size() > s.most) {
    const auto brings = [&](const Entry& e) {
      return Luminance(e.cd) * Times(e.area, s) / std::max(Distance2(e.place, scan.camera), 1e4f);
    };
    std::stable_sort(entries_.begin(), entries_.end(),
                     [&](const Entry& a, const Entry& b) { return brings(a) > brings(b); });
    entries_.resize(s.most);
  }
}

float FoundLamps::Times(float area, const Settings& s) {
  const float up_to = std::clamp(area, s.small_area, s.large_area);
  const float times = s.times * std::sqrt(s.small_area / up_to);
  if (!(area > s.large_area) || !(times > 1)) return times;
  // (A straight line down to 1 between the two sizes, both sides by their logarithm.)
  const float way = std::log(area / s.large_area) / std::log(s.flat_area / s.large_area);
  return std::pow(times, 1 - std::min(way, 1.0f));
}

void FoundLamps::Give(const Settings& s, std::vector<lamps::Lamp>* lamps) const {
  if (!(s.times > 0)) return;
  for (const Entry& e : entries_) {
    if (!e.counts || (e.copy && !s.copies)) continue;
    lamps::Lamp l = {};
    const float times = Times(e.area, s);
    const float facing = Length(e.facing);
    for (int k = 0; k < 3; ++k) {
      l.position[k] = e.place[k] + (facing > 0.1f ? s.before * e.facing[k] / facing : 0);
      l.color[k] = e.cd[k] * times * 1e4f;
    }
    l.inv_radius = 1 / kOwnReach;
    l.source_radius = std::clamp(std::max(e.spread, 100 * std::sqrt(e.area / 3.14159265f)), 2.0f, 25.0f);
    l.spot_cos = -2;
    l.key = e.id;
    lamps->push_back(l);
  }
}

void FoundLamps::Looks(std::vector<Look>* looks, std::vector<uint32_t>* ids) const {
  looks->clear();
  ids->clear();
  for (const Entry& e : entries_) {
    if (!e.counts || looks->size() >= FF7RT_SCAN_LOOKS) continue;
    looks->push_back({{e.place[0], e.place[1], e.place[2]}, std::max(10.0f, 100 * std::sqrt(e.area / 3.14159265f))});
    ids->push_back(e.id);
  }
}

Ask FoundLamps::Asks(const Settings& s) {
  Entry* next = nullptr;
  if (s.copies && s.times > 0)
    for (Entry& e : entries_)
      if (e.counts && e.in_picture && !e.alone && now_ - e.asked > s.copies_every &&
          (next == nullptr || e.asked < next->asked))
        next = &e;
  if (next == nullptr) return {};
  next->asked = now_;
  Ask ask;
  ask.id = next->id;
  memcpy(ask.glass.place, next->place, sizeof(next->place));
  // (The bulbs of a chandelier hang round its middle.)
  ask.glass.radius = std::max({10.0f, 100 * std::sqrt(next->area / 3.14159265f), 1.5f * next->spread});
  memcpy(ask.facing, next->facing, sizeof(next->facing));
  ask.within = s.copies_within * next->share;
  return ask;
}

size_t FoundLamps::copies() const {
  return static_cast<size_t>(std::count_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.copy; }));
}

}  // namespace ff7rt::lamp_scan
