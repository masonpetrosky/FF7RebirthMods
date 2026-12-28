// Stage 7 item 6: the glowing props as lights on the CPU (glow.hpp): a piece as a glow light, and the props kept
// across frames. No device: the CPU tests link it alone (tests/lamps_test.cpp).
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

#include "glow.hpp"
#include "survey.hpp"

namespace ff7rt::glow {

namespace {

constexpr float kPi = 3.14159265f;
const float kLum[3] = {0.2126f, 0.7152f, 0.0722f};

float Luminance(const float c[3]) {
  return c[0] * kLum[0] + c[1] * kLum[1] + c[2] * kLum[2];
}

// A glow light's light (BuildTree's leaf's, nits cm^2): its glow's luminance times the most it shows any way times
// its most open side's openness (a sixteenth at least).
double LightOf(const lamps::Lamp& l) {
  const double total = std::sqrt(double{l.direction[0]} * l.direction[0] + double{l.direction[1]} * l.direction[1] +
                                 double{l.direction[2]} * l.direction[2]);
  const double toward = std::max(0.0f, l.spot_scale), against = std::max(0.0f, l.extra);
  const double across = std::max(0.0, total - toward - against);
  double open = 1.0 / 16;
  for (int s = 0; s < 3; ++s) open = std::max(open, ((l.marked >> (10 * s)) & 1023u) / 1023.0);
  return Luminance(l.color) * std::max(toward, std::max(against, across)) * open;
}

// The mean of what it shows all ways (Shows) times its glow: a lamp's strength (cd).
double MeanCandela(const lamps::Lamp& l) {
  const double total = std::hypot(l.direction[0], l.direction[1], l.direction[2]);
  const double toward = std::max(0.0f, l.spot_scale), against = std::max(0.0f, l.extra);
  const double across = std::max(0.0, total - toward - against);
  double shown = 0;
  for (const double c : {0.125, 0.375, 0.625, 0.875}) {
    const double side = across * across * (1 - c * c);
    shown += std::sqrt(toward * toward * c * c + side) + std::sqrt(against * against * c * c + side);
  }
  return Luminance(l.color) * shown / 8 * 1e-4;
}

// A lamp's of the game's with what it is given beside its own light: a spot's spread all round.
float LampCandela(const lamps::Lamp& l) {
  const float cd = Luminance(l.color) * 1e-4f;
  return l.spot_cos > -2 ? cd * (1 - l.spot_cos) / 2 : cd * (1 + std::max(l.spot_scale, 0.0f));
}

}  // namespace

float Most(const Piece& p) {
  return std::max(p.toward, std::max(p.against, p.across));
}

bool ToLamp(const Piece& p, float prop_most, const Settings& settings, lamps::Lamp* lamp) {
  for (int a = 0; a < 3; ++a)
    if (!std::isfinite(p.centre[a]) || !std::isfinite(p.glow[a]) || p.glow[a] < 0 || !std::isfinite(p.axis[a]))
      return false;
  if (!(p.radius >= 0) || !(p.radius < settings.max_radius) || !(p.toward >= 0) || !(p.against >= 0) ||
      !(p.across >= 0) || !std::isfinite(p.toward + p.against + p.across))
    return false;
  const float total = p.toward + p.against + p.across, lum = Luminance(p.glow);
  // (A section's glow is a mean of samples at most survey::kEmissiveMaxSample: one brighter is no glow of the game's.)
  if (!(total > 0) || !(lum > 0) || !(lum <= survey::kEmissiveMaxSample)) return false;
  // Its prop's light over pi at distance d, the way it shines most: lum x prop_most / (pi d^2); floor_nits at the
  // reach.
  const float least = 2 * p.radius + 50;
  const float most = std::max(prop_most, Most(p));
  const float reach =
      std::clamp(std::sqrt(lum * most / (kPi * settings.floor_nits)), least, std::max(settings.max_reach, least));
  *lamp = lamps::Lamp{};
  memcpy(lamp->position, p.centre, sizeof(lamp->position));
  lamp->inv_radius = 1 / reach;
  memcpy(lamp->color, p.glow, sizeof(lamp->color));
  lamp->source_radius = p.radius;
  for (int a = 0; a < 3; ++a) lamp->direction[a] = p.axis[a] * total;
  lamp->spot_cos = -2;
  lamp->spot_scale = p.toward;
  lamp->key = p.key + 1;
  lamp->extra = p.against;
  for (int s = 0; s < 3; ++s) {
    const float open = std::isfinite(p.open[s]) ? std::clamp(p.open[s], 0.0f, 1.0f) : 1.0f;
    lamp->marked |= static_cast<uint32_t>(std::lround(open * 1023)) << (10 * s);
  }
  return true;
}

float Shows(const lamps::Lamp& lamp, const float dir[3]) {
  const float* d = lamp.direction;
  const float total = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (!(total > 0)) return 0;
  const float c = (d[0] * dir[0] + d[1] * dir[1] + d[2] * dir[2]) / total;
  const float along = c >= 0 ? lamp.spot_scale : lamp.extra;
  const float across = std::max(0.0f, total - lamp.spot_scale - lamp.extra);
  return std::sqrt(along * along * c * c + across * across * std::max(0.0f, 1 - c * c));
}

lamps::Settings KeptSettings() {
  lamps::Settings s;
  s.max_kept = lamps::kMaxLamps;
  s.missed_frames = 0xFFFFFFFFu;  // (follow's rules decide)
  s.mark_updates = 0;
  s.fade_seconds = 0.25;
  s.follow = true;
  s.confirm_updates = 2;
  return s;
}

void Lights::Clear() {
  seen_.clear();
  seen_free_.clear();
  seen_by_key_.clear();
  given_seen_.clear();
  given_scale_.clear();
  given_prop_.clear();
  for (Generation& g : generations_) g = Generation{};
  seen_stats_ = SeenStats{};
  kept_.Clear();
  sets_.clear();
  free_.clear();
  found_.clear();
  given_.clear();
  given_boxes_.clear();
  tree_.clear();
  tree_stats_ = TreeStats{};
  room_fade_.clear();
  last_now_ = 0;
  new_view_ = true;
  room_ = RoomStats{};
  arrival_ = Arrival{};
}

float Lights::LiftOf(const lamps::Lamp& prop, const Set& set, const Settings& settings) const {
  constexpr float kSlack = 1.05f;
  const Lift& l = settings.lift;
  const float glow = Luminance(set.glow);
  if (!(settings.white > 0) || !(set.cd > 0) || !(set.glow[0] > 0) || set.glow[1] > kSlack * set.glow[0] ||
      set.glow[2] > kSlack * set.glow[1])
    return 1;
  const float times =
      std::min({l.whites * settings.white / glow, l.times, l.most / set.cd, l.a_nit * settings.white / set.cd});
  if (!(times > 1)) return 1;
  const float within = prop.source_radius + l.own;
  float own = 0;
  for (auto h = std::lower_bound(hung_.begin(), hung_.end(), prop.position[0] - within,
                                 [](const Hung& a, float x) { return a.at[0] < x; });
       h != hung_.end() && h->at[0] <= prop.position[0] + within; ++h) {
    const float dx = h->at[0] - prop.position[0], dy = h->at[1] - prop.position[1], dz = h->at[2] - prop.position[2];
    if (dx * dx + dy * dy + dz * dz <= within * within) own += h->cd;
  }
  return std::max(times - own / set.cd, 1.0f);
}

void Lights::Update(const std::vector<Piece>& pieces, const Settings& settings, const float clip[16],
                    const float pre[3], const float camera[3], double now, const std::vector<lamps::Lamp>& lamps) {
  ++updates_;
  found_.clear();
  // The pieces by prop (the find writes them in no order).
  std::vector<uint32_t> order(pieces.size());
  std::iota(order.begin(), order.end(), 0u);
  std::stable_sort(order.begin(), order.end(),
                   [&](uint32_t a, uint32_t b) { return pieces[a].found < pieces[b].found; });
  for (size_t at = 0; at < order.size();) {
    size_t end = at;
    float prop_most = 0;
    while (end < order.size() && pieces[order[end]].found == pieces[order[at]].found)
      prop_most += Most(pieces[order[end++]]);
    Set set;
    set.update = updates_;
    double area = 0, centre[3] = {};
    for (size_t k = at; k < end; ++k) {
      const Piece& p = pieces[order[k]];
      lamps::Lamp light;
      if (!ToLamp(p, prop_most, settings, &light)) continue;
      set.lights.push_back(light);
      set.boxes.push_back(p.box);
      set.light += LightOf(light);
      set.cd += static_cast<float>(MeanCandela(light));
      area += p.area;
      for (int a = 0; a < 3; ++a) centre[a] += double{p.area} * p.centre[a];
    }
    const Piece& first = pieces[order[at]];
    at = end;
    if (set.lights.empty() || !(area > 0)) continue;
    memcpy(set.glow, first.glow, sizeof(set.glow));
    // The prop as a lamp (the class's comment).
    lamps::Lamp prop{};
    for (int a = 0; a < 3; ++a) prop.position[a] = static_cast<float>(centre[a] / area);
    float radius = 0, reach = 0;
    for (const lamps::Lamp& l : set.lights) {
      const float dx = l.position[0] - prop.position[0], dy = l.position[1] - prop.position[1],
                  dz = l.position[2] - prop.position[2];
      radius = std::max(radius, std::sqrt(dx * dx + dy * dy + dz * dz) + l.source_radius);
      reach = std::max(reach, 1 / l.inv_radius);
    }
    prop.inv_radius = 1 / reach;
    memcpy(prop.color, set.glow, sizeof(prop.color));
    prop.source_radius = radius;
    prop.spot_cos = -2;
    prop.key = (first.key >> 6) + 1;
    uint32_t index;
    if (!free_.empty()) {
      index = free_.back();
      free_.pop_back();
      sets_[index] = std::move(set);
    } else {
      index = static_cast<uint32_t>(sets_.size());
      sets_.push_back(std::move(set));
    }
    prop.extra = static_cast<float>(index);
    found_.push_back(prop);
  }
  lamps::Settings kept_settings = KeptSettings();
  // (A cut's first find lights its shot: there is no picture before it that a prop found once by mistake would flash
  // in.)
  if (new_view_) kept_settings.confirm_updates = 1;
  kept_.Update(found_, clip, pre, camera, now, kept_settings);
  // Their pieces, each prop's light faded as the kept list fades it (its colour over its glow) and as it gains or
  // loses its room (given()'s comment).
  given_.clear();
  given_boxes_.clear();
  given_prop_.clear();
  room_ = RoomStats{};
  hung_.clear();
  if (settings.white > 0)
    for (const lamps::Lamp& l : lamps) hung_.push_back({{l.position[0], l.position[1], l.position[2]}, LampCandela(l)});
  std::sort(hung_.begin(), hung_.end(), [](const Hung& a, const Hung& b) { return a.at[0] < b.at[0]; });
  lifted_ = 0;
  strongest_ = 0;
  const std::vector<lamps::Lamp>& props = kept_.given();
  std::vector<float> fade(props.size(), -1.0f);
  const std::vector<uint32_t>& remap = kept_.remap();
  for (size_t i = 0; i < remap.size() && i < room_fade_.size(); ++i)
    if (remap[i] < fade.size()) fade[remap[i]] = room_fade_[i];
  struct Want {
    double importance;
    uint32_t prop, set;
    float share;  // the kept list's
    float lift;
  };
  std::vector<Want> wants;
  std::vector<uint8_t> used(sets_.size(), 0), wanted(props.size(), 0);
  for (uint32_t k = 0; k < props.size(); ++k) {
    const lamps::Lamp& prop = props[k];
    const uint32_t index = static_cast<uint32_t>(prop.extra);
    if (!(prop.extra >= 0) || index >= sets_.size() || sets_[index].lights.empty()) continue;
    used[index] = 1;
    const Set& set = sets_[index];
    const int c = set.glow[0] >= set.glow[1] && set.glow[0] >= set.glow[2] ? 0 : set.glow[1] >= set.glow[2] ? 1 : 2;
    const float share = set.glow[c] > 0 ? std::clamp(prop.color[c] / set.glow[c], 0.0f, 1.0f) : 0.0f;
    if (!(share > 0)) continue;  // (one gone: no colour)
    double d2 = 0;
    for (int a = 0; a < 3; ++a) d2 += (double{prop.position[a]} - camera[a]) * (double{prop.position[a]} - camera[a]);
    d2 = std::max({d2, double{prop.source_radius} * prop.source_radius, 1.0});
    const float lift = LiftOf(prop, set, settings);
    lifted_ += lift > 1;
    strongest_ = std::max(strongest_, set.cd * lift);
    wants.push_back({set.light * share * lift / d2 * (fade[k] > 0 ? kRoomKeep : 1.0), k, index, share, lift});
    wanted[k] = 1;
  }
  std::stable_sort(wants.begin(), wants.end(),
                   [](const Want& a, const Want& b) { return a.importance > b.importance; });
  std::vector<uint8_t> in(props.size(), 0);
  uint32_t room = kMaxGiven - kRoomForGoing;
  for (const Want& w : wants) {
    const uint32_t pieces_of = static_cast<uint32_t>(sets_[w.set].lights.size());
    if (pieces_of > room) continue;
    in[w.prop] = 1;
    room -= pieces_of;
  }
  arrival_ = Arrival{};
  if (new_view_ && kept_.stats().came_at_once != 0) {
    arrival_.props = kept_.stats().came_at_once;
    for (const Want& w : wants) {
      if (in[w.prop] == 0) continue;
      const float cd = sets_[w.set].cd * w.lift * w.share;
      const float reach =
          settings.white > 0 ? std::sqrt(cd * 1e4f / (kPi * 0.01f * settings.white)) : settings.max_reach;
      for (int a = 0; a < 3; ++a) {
        const float at = props[w.prop].position[a], by = std::min(reach, settings.max_reach);
        arrival_.low[a] = std::min(arrival_.low[a], at - by);
        arrival_.high[a] = std::max(arrival_.high[a], at + by);
      }
    }
  }
  const float step = new_view_ || !(kept_settings.fade_seconds > 0)
                         ? 1.0f
                         : static_cast<float>(std::clamp((now - last_now_) / kept_settings.fade_seconds, 0.0, 1.0));
  for (const Want& w : wants) {
    float& f = fade[w.prop];
    if (in[w.prop] != 0) {
      f = f < 0 ? 1.0f : std::min(1.0f, f + step);
    } else {
      f = f < 0 ? 0.0f : std::max(0.0f, f - step);
      ++room_.past;
      room_.going += f > 0;
    }
  }
  for (int pass = 0; pass < 2; ++pass)
    for (const Want& w : wants) {
      if ((in[w.prop] != 0) != (pass == 0) || !(fade[w.prop] > 0)) continue;
      const Set& set = sets_[w.set];
      if (given_.size() + set.lights.size() > kMaxGiven) {
        fade[w.prop] = 0;
        ++room_.cut;
        continue;
      }
      const float share = w.share * w.lift * lamps::FadeShare(fade[w.prop]);
      for (size_t i = 0; i < set.lights.size(); ++i) {
        lamps::Lamp light = set.lights[i];
        for (float& x : light.color) x *= share;
        given_.push_back(light);
        given_boxes_.push_back(set.boxes[i]);
        given_prop_.push_back(w.prop);
      }
    }
  for (size_t k = 0; k < props.size(); ++k)
    if (wanted[k] == 0) fade[k] = -1;  // (gone, or no set: new to the room if it comes again)
  room_fade_ = std::move(fade);
  last_now_ = now;
  new_view_ = false;
  // Their tree, with them until the next update (probes::UploadLamps copies it), each light's light times what it
  // has shown (R4).
  AssignSeen();
  tree_.clear();
  tree_stats_ = TreeStats{};
  if (!given_.empty())
    BuildTree(given_.data(), static_cast<uint32_t>(given_.size()), &tree_, &tree_stats_, given_scale_.data());
  // A set no prop gives, made before this update, is free (one made in it may be a prop's still pending).
  for (uint32_t i = 0; i < sets_.size(); ++i)
    if (!used[i] && sets_[i].update != updates_ && !sets_[i].lights.empty()) {
      sets_[i].lights.clear();
      sets_[i].boxes.clear();
      free_.push_back(i);
    }
}

void Lights::Rescale() {
  given_scale_.resize(given_.size());
  const double prior = learning_.prior;
  for (size_t at = 0; at < given_.size();) {
    size_t end = at;
    double met = 0, through = 0;
    for (; end < given_.size() && given_prop_[end] == given_prop_[at]; ++end) {
      met += seen_[given_seen_[end]].met;
      through += seen_[given_seen_[end]].through;
    }
    const double prop = (met + prior) / (through + prior);
    for (; at < end; ++at) {
      const Seen& s = seen_[given_seen_[at]];
      const double v = (s.met + prior * prop) / (s.through + prior);
      const double f = learning_.power == 1 ? v : std::pow(v, double{learning_.power});
      given_scale_[at] = static_cast<float>(std::clamp(f, double{learning_.floor}, 1.0));
    }
  }
}

void Lights::AssignSeen() {
  ++generation_;
  given_seen_.resize(given_.size());
  given_scale_.resize(given_.size());
  for (size_t i = 0; i < given_.size(); ++i) {
    const lamps::Lamp& l = given_[i];
    std::vector<uint32_t>& same_key = seen_by_key_[l.key];
    uint32_t at = ~0u;
    for (uint32_t e : same_key) {
      const Seen& s = seen_[e];
      const float dx = s.position[0] - l.position[0], dy = s.position[1] - l.position[1],
                  dz = s.position[2] - l.position[2];
      if (dx * dx + dy * dy + dz * dz <= kSeenNear * kSeenNear) {
        at = e;
        break;
      }
    }
    if (at == ~0u) {
      if (!seen_free_.empty()) {
        at = seen_free_.back();
        seen_free_.pop_back();
      } else {
        at = static_cast<uint32_t>(seen_.size());
        seen_.emplace_back();
      }
      Seen& s = seen_[at];
      s = Seen{};
      s.key = l.key;
      memcpy(s.position, l.position, sizeof(s.position));
      same_key.push_back(at);
    }
    seen_[at].given = generation_;
    given_seen_[i] = at;
  }
  Rescale();
  Generation& g = generations_[generation_ % kGenerations];
  g.number = generation_;
  g.seen = given_seen_;
  // Let go of the lights not given for kSeenForget generations (no generation kept names them).
  for (uint32_t e = 0; e < seen_.size(); ++e) {
    Seen& s = seen_[e];
    if (s.key == 0 || s.given + kSeenForget >= generation_) continue;
    auto it = seen_by_key_.find(s.key);
    if (it != seen_by_key_.end()) {
      std::erase(it->second, e);
      if (it->second.empty()) seen_by_key_.erase(it);
    }
    s = Seen{};
    seen_free_.push_back(e);
  }
}

bool Lights::Learn(const SeenRecord& record) {
  const Generation& g = generations_[record.generation % kGenerations];
  if (record.generation == 0 || g.number != record.generation) {
    ++seen_stats_.dropped;
    return false;
  }
  const size_t n = std::min({g.seen.size(), record.counts.size(), size_t{record.lights}});
  for (size_t i = 0; i < n; ++i) {
    Seen& s = seen_[g.seen[i]];
    if (s.key == 0) continue;  // (let go since)
    const SeenCounts& c = record.counts[i];
    s.through = s.through * learning_.keep + c.through;
    s.met = s.met * learning_.keep + c.met;
  }
  Rescale();
  RefitTree(given_.data(), static_cast<uint32_t>(given_.size()), given_scale_.data(), &tree_);
  // (The record's lights given now too: their picks against their factor now.)
  double picks = 0, hidden = 0;
  float least_shown = 1;
  seen_stats_.picks = seen_stats_.through = seen_stats_.met = 0;
  for (size_t i = 0; i < n; ++i) {
    seen_stats_.picks += record.counts[i].picks;
    seen_stats_.through += record.counts[i].through;
    seen_stats_.met += record.counts[i].met;
  }
  if (record.generation == generation_)
    for (size_t i = 0; i < n && i < given_scale_.size(); ++i) {
      const SeenCounts& c = record.counts[i];
      picks += c.picks;
      if (given_scale_[i] <= learning_.floor) hidden += c.picks;
      if (c.through >= 64 && c.met * 4 >= c.through) least_shown = std::min(least_shown, given_scale_[i]);
    }
  seen_stats_.records++;
  seen_stats_.hidden_picks = picks > 0 ? hidden / picks : 0.0;
  seen_stats_.least_shown = least_shown;
  seen_stats_.lights = static_cast<uint32_t>(n);
  return true;
}

void Lights::Forget() {
  for (Seen& s : seen_) s.through = s.met = 0;
  for (float& f : given_scale_) f = 1;
  ++generation_;
  Generation& g = generations_[generation_ % kGenerations];
  g.number = generation_;
  g.seen = given_seen_;
  RefitTree(given_.data(), static_cast<uint32_t>(given_.size()), given_scale_.data(), &tree_);
}

namespace {

// A tree node's bound (BuildTree), in doubles until written.
struct Bound {
  double centre[3] = {};
  double radius = 0;
  double light = 0;
  double axis[3] = {0, 0, 1};
  double spread = 0;  // the cone's half angle (rad; kPi and over: every way)
  bool two_sided = false;
};

constexpr double kSpreadMargin = 2e-3;  // rad: the cones' arithmetic
constexpr double kAxisMargin = 3e-3;    // on a cone's term: its axis's rounding (three unorm10: 1.7e-3 at most)

double Length(const double v[3]) {
  return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

Bound LeafBound(const lamps::Lamp& l) {
  Bound b;
  for (int a = 0; a < 3; ++a) b.centre[a] = l.position[a];
  b.radius = std::max(0.0f, l.source_radius);
  double dir[3] = {l.direction[0], l.direction[1], l.direction[2]};
  const double total = Length(dir);
  double toward = std::max(0.0f, l.spot_scale), against = std::max(0.0f, l.extra);
  const double across = std::max(0.0, total - toward - against);
  for (int a = 0; a < 3; ++a) b.axis[a] = total > 0 ? dir[a] / total : a == 2;
  if (against > toward) {  // (its larger side along its axis)
    std::swap(toward, against);
    for (double& x : b.axis) x = -x;
  }
  b.light = LightOf(l);
  const bool flat = across <= 1e-3 * total, one_sided = against <= 1e-3 * total;
  b.two_sided = flat && !one_sided;
  b.spread = flat ? 0.0 : one_sided ? kPi / 2 : kPi;
  return b;
}

Bound Union(const Bound& a, const Bound& b) {
  Bound u;
  // The sphere round both.
  double d[3];
  for (int k = 0; k < 3; ++k) d[k] = b.centre[k] - a.centre[k];
  const double dist = Length(d);
  if (dist + b.radius <= a.radius) {
    memcpy(u.centre, a.centre, sizeof(u.centre));
    u.radius = a.radius;
  } else if (dist + a.radius <= b.radius) {
    memcpy(u.centre, b.centre, sizeof(u.centre));
    u.radius = b.radius;
  } else {
    u.radius = (dist + a.radius + b.radius) / 2;
    for (int k = 0; k < 3; ++k) u.centre[k] = a.centre[k] + d[k] * ((u.radius - a.radius) / dist);
  }
  u.light = a.light + b.light;
  u.two_sided = a.two_sided || b.two_sided;
  // The cone round both (pbrt-v4's DirectionCone Union).
  memcpy(u.axis, a.axis, sizeof(u.axis));
  u.spread = kPi;
  if (a.spread >= kPi || b.spread >= kPi) return u;
  double cross[3] = {a.axis[1] * b.axis[2] - a.axis[2] * b.axis[1], a.axis[2] * b.axis[0] - a.axis[0] * b.axis[2],
                     a.axis[0] * b.axis[1] - a.axis[1] * b.axis[0]};
  const double sin_d = Length(cross), cos_d = a.axis[0] * b.axis[0] + a.axis[1] * b.axis[1] + a.axis[2] * b.axis[2];
  const double theta_d = std::atan2(sin_d, cos_d);
  if (std::min(theta_d + b.spread, double{kPi}) <= a.spread) {
    u.spread = a.spread;
    return u;
  }
  if (std::min(theta_d + a.spread, double{kPi}) <= b.spread) {
    memcpy(u.axis, b.axis, sizeof(u.axis));
    u.spread = b.spread;
    return u;
  }
  const double theta_o = (a.spread + theta_d + b.spread) / 2;
  if (theta_o >= kPi || !(sin_d > 1e-9)) return u;  // (every way; opposite axes too)
  // a's axis turned theta_o - a.spread toward b's, in their plane.
  const double turn = theta_o - a.spread;
  double toward_b[3];
  for (int k = 0; k < 3; ++k) toward_b[k] = (b.axis[k] - a.axis[k] * cos_d) / sin_d;
  for (int k = 0; k < 3; ++k) u.axis[k] = a.axis[k] * std::cos(turn) + toward_b[k] * std::sin(turn);
  const double length = Length(u.axis);
  for (double& x : u.axis) x /= length;
  u.spread = theta_o;
  return u;
}

// A unit vector as three unorm10, x low (glow_lights.hlsli's GlowAxis: q / 511.5 - 1).
uint32_t AxisEncode(const double v[3]) {
  uint32_t word = 0;
  for (int a = 0; a < 3; ++a)
    word |= static_cast<uint32_t>(std::lround(std::clamp((v[a] + 1) * 511.5, 0.0, 1023.0))) << (10 * a);
  return word;
}

// A cone's term (glow_lights.hlsli's GlowImportance) for its half angle: the sine up to 90 degrees, then 1 + the
// excess over 90 degrees in right angles (2: every way).
double ConeTerm(double spread) {
  const double right = double{kPi} / 2;
  return spread <= right ? std::sin(spread) : 1 + std::min(spread - right, right) / right;
}

struct Node {
  float centre[3];
  float radius;
  float light;
  uint32_t axis;
  float cone;
  uint32_t child;
};
static_assert(sizeof(Node) == FF7RT_GLOW_NODE_BYTES, "glow_shared.h's node");

struct TreeBuilder {
  std::vector<Bound> leaves;
  std::vector<uint32_t> order;
  std::vector<Node> nodes;
  uint32_t next = 1, depth = 0;

  void Write(uint32_t n, const Bound& b, uint32_t child) {
    Node& node = nodes[n];
    double farthest = 0;
    for (int a = 0; a < 3; ++a) {
      node.centre[a] = static_cast<float>(b.centre[a]);
      farthest = std::max(farthest, std::abs(b.centre[a]));
    }
    node.radius = static_cast<float>(b.radius * (1 + 1e-6) + 1e-3 + 1e-6 * farthest);  // (rounding: round, not in)
    node.light = static_cast<float>(b.light);
    node.axis = AxisEncode(b.axis);
    node.cone = static_cast<float>(ConeTerm(b.spread + kSpreadMargin) + kAxisMargin);
    node.child = child | (b.two_sided ? FF7RT_GLOW_TWO_SIDED : 0u);
  }

  Bound Build(uint32_t n, uint32_t first, uint32_t end, uint32_t level) {
    if (end - first == 1) {
      const Bound& b = leaves[order[first]];
      Write(n, b, FF7RT_GLOW_LEAF | order[first]);
      depth = std::max(depth, level);
      return b;
    }
    double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
    for (uint32_t k = first; k < end; ++k)
      for (int a = 0; a < 3; ++a) {
        lo[a] = std::min(lo[a], leaves[order[k]].centre[a]);
        hi[a] = std::max(hi[a], leaves[order[k]].centre[a]);
      }
    const int axis = hi[0] - lo[0] >= hi[1] - lo[1] ? (hi[0] - lo[0] >= hi[2] - lo[2] ? 0 : 2)
                                                    : (hi[1] - lo[1] >= hi[2] - lo[2] ? 1 : 2);
    const uint32_t mid = first + (end - first) / 2;
    std::nth_element(order.begin() + first, order.begin() + mid, order.begin() + end,
                     [&](uint32_t x, uint32_t y) { return leaves[x].centre[axis] < leaves[y].centre[axis]; });
    const uint32_t child = next;
    next += 2;
    const Bound left = Build(child, first, mid, level + 1), right = Build(child + 1, mid, end, level + 1);
    const Bound both = Union(left, right);
    Write(n, both, child);
    return both;
  }
};

}  // namespace

void BuildTree(const lamps::Lamp* lights, uint32_t count, std::vector<uint8_t>* out, TreeStats* stats,
               const float* scale) {
  if (stats != nullptr) *stats = TreeStats{};
  count = std::min(count, kMaxGiven);
  if (lights == nullptr || count == 0) return;
  TreeBuilder tree;
  tree.leaves.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    tree.leaves.push_back(LeafBound(lights[i]));
    if (scale != nullptr) tree.leaves.back().light *= scale[i];
  }
  tree.order.resize(count);
  std::iota(tree.order.begin(), tree.order.end(), 0u);
  tree.nodes.resize(size_t{2} * count - 1);
  tree.Build(0, 0, count, 0);
  const size_t start = out->size(), bytes = tree.nodes.size() * sizeof(Node);
  out->resize(start + bytes);
  memcpy(out->data() + start, tree.nodes.data(), bytes);
  if (stats != nullptr) {
    stats->lights = count;
    stats->nodes = static_cast<uint32_t>(tree.nodes.size());
    stats->depth = tree.depth;
  }
}

void RefitTree(const lamps::Lamp* lights, uint32_t count, const float* scale, std::vector<uint8_t>* tree) {
  const size_t n = tree->size() / sizeof(Node);
  if (lights == nullptr || n == 0 || n != size_t{2} * std::min(count, kMaxGiven) - 1) return;
  std::vector<Node> nodes(n);
  memcpy(nodes.data(), tree->data(), n * sizeof(Node));
  std::vector<double> light(n);
  for (size_t k = n; k-- > 0;) {
    const uint32_t child = nodes[k].child & FF7RT_GLOW_INDEX;
    if ((nodes[k].child & FF7RT_GLOW_LEAF) != 0) {
      if (child >= count) return;
      light[k] = LightOf(lights[child]) * (scale != nullptr ? scale[child] : 1.0f);
    } else {
      if (child + 1 >= n || child <= k) return;
      light[k] = light[child] + light[child + 1];
    }
    nodes[k].light = static_cast<float>(light[k]);
  }
  memcpy(tree->data(), nodes.data(), n * sizeof(Node));
}

}  // namespace ff7rt::glow
