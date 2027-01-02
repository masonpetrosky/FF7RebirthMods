// What the kept list of the game's lamps does in play, from a session's record (LampLog=3's *.lamps):
// lamps_replay.exe FOLDER [--every]. For each shot, the last shot's lamps it does not draw and what became of them;
// then how well the engine's own bound of a light (GameSphere) tells the lamps the game draws. --every: every shot,
// not only those with a lamp kept. lamps_replay.exe --cuts FOLDER: what each cut changed, in its first frame and its
// second. --tells FOLDER: which lamps tell the bounce cache of a change (FF7RT_LAMP_TELLS), and how long.
// --motion FOLDER: the most undrawn lamps still giving light in each shot, and the brightest of them.
// --found FOLDER WHITE: follow the detected lights through the fixture test at fixed white in nits.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "lamps/lamps.hpp"

using namespace ff7rt::lamps;
namespace fs = std::filesystem;

namespace {

struct Update {
  Recorded head;
  std::vector<Lamp> drawn;
};

std::vector<Update> Read(const fs::path& folder) {
  std::vector<fs::path> files;
  for (const auto& f : fs::directory_iterator(folder))
    if (f.path().extension() == ".lamps") files.push_back(f.path());
  std::sort(files.begin(), files.end());
  std::vector<Update> all;
  for (const fs::path& file : files) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    for (size_t at = 0; at + sizeof(Recorded) <= bytes.size();) {
      Update u;
      memcpy(&u.head, &bytes[at], sizeof(u.head));
      at += sizeof(u.head);
      if (at + u.head.count * sizeof(Lamp) > bytes.size()) break;
      u.drawn.resize(u.head.count);
      if (u.head.count != 0) memcpy(u.drawn.data(), &bytes[at], u.head.count * sizeof(Lamp));
      at += u.head.count * sizeof(Lamp);
      all.push_back(std::move(u));
    }
  }
  return all;
}

// The engine's own bound of a light (FSpotLightSceneProxy::GetBoundingSphere, stock 4.26), beside our CullSphere: a
// spot's about the point half-way down its axis, reaching to the cone's rim; a point light's its reach. What the game
// draws a light by, where its own is stock.
void GameSphere(const Lamp& lamp, float centre[3], float* radius) {
  const float r = 1.0f / lamp.inv_radius;
  const bool spot = lamp.spot_cos > -2;
  for (int i = 0; i < 3; ++i) centre[i] = lamp.position[i] - (spot ? 0.5f * r * lamp.direction[i] : 0.0f);
  *radius = spot ? r * std::sqrt(std::max(0.0f, 1.25f - std::clamp(lamp.spot_cos, -1.0f, 1.0f))) : r;
}

// How far (cm) a sphere reaches into the view; below 0, how far it stays out.
float Reach(const Recorded& view, const float centre[3], float radius) {
  float lo = -100000, hi = 100000;  // the radius that just meets it
  for (int i = 0; i < 40; ++i) {
    const float mid = (lo + hi) / 2;
    (SphereInView(view.clip, view.pre, centre, mid) ? hi : lo) = mid;
  }
  return radius - hi;
}

float ReachOf(const Recorded& view, const Lamp& l, bool game) {
  float centre[3], radius;
  if (game) GameSphere(l, centre, &radius);
  else CullSphere(l, centre, &radius);
  return Reach(view, centre, radius);
}

const Lamp* Find(const std::vector<Lamp>& in, const Lamp& l) {
  for (const Lamp& k : in)
    if (SameLight(k, l)) return &k;
  return nullptr;
}

void Print(const char* what, const Recorded& view, const Lamp& l, const char* after) {
  float d = 0;
  for (int a = 0; a < 3; ++a) d += (l.position[a] - view.camera[a]) * (l.position[a] - view.camera[a]);
  printf("  %s: %s at %.0f %.0f %.0f, %.1f m off, reach %.1f m, source %.0f cm, colour %.0f %.0f %.0f", what,
         l.spot_cos > -2 ? "spot" : "point", l.position[0], l.position[1], l.position[2], std::sqrt(d) / 100,
         0.01f / l.inv_radius, l.source_radius, l.color[0], l.color[1], l.color[2]);
  if (l.spot_cos > -2) printf(", half cone %.0f deg", std::acos(std::clamp(l.spot_cos, -1.f, 1.f)) * 57.29578f);
  printf("; into the view by ours %.0f cm, by the game's %.0f%s\n", ReachOf(view, l, false), ReachOf(view, l, true),
         after);
}

// The light a lamp gives a metre away, in nits off a white wall: how much its coming or going can matter.
float Bright(const Lamp& l) {
  return (0.2126f * l.color[0] + 0.7152f * l.color[1] + 0.0722f * l.color[2]) / 1e4f;
}

// LampLog=3 records the scan before the fixture test. Compare each detection with the light
// actually given to the probes, including frames after it leaves view. The recording has no exposure.
int FoundLight(const std::vector<Update>& all, float white) {
  if (all.empty()) return printf("no recorded lamp updates\n"), 1;
  struct Counts {
    size_t input = 0, given = 0, lit = 0;
    float first[3] = {};
  };
  std::map<uint32_t, Counts> sources;
  Settings settings;
  settings.white = white;
  KeptList list;
  for (const auto& update : all) {
    const auto& v = update.head;
    if (v.cut) list.NewView();
    list.Update(update.drawn, v.clip, v.pre, v.camera, v.seconds, settings);
    for (const Lamp& l : update.drawn) {
      if (!l.FoundKey()) continue;
      auto& count = sources[l.FoundKey()];
      if (count.input++ == 0) std::copy_n(l.position, 3, count.first);
    }
    for (const Lamp& l : list.given()) {
      if (!l.FoundKey()) continue;
      auto& count = sources[l.FoundKey()];
      ++count.given;
      if (Bright(l) > 0) ++count.lit;
    }
  }
  printf("%zu updates at %.1f nit white, %zu scan keys\n", all.size(), white, sources.size());
  for (const auto& [key, n] : sources)
    printf("key %u first at %.0f %.0f %.0f cm, %zu detections, %zu given, %zu with light\n", key, n.first[0],
           n.first[1], n.first[2], n.input, n.given, n.lit);
  return 0;
}

// Each cut's changes: the lamps that came, went, or have another colour, the brightest first.
int Cuts(const std::vector<Update>& all) {
  KeptList list;
  const Settings settings;
  uint32_t shot = 0;
  for (size_t i = 0; i < all.size(); ++i) {
    const Recorded& view = all[i].head;
    const std::vector<Lamp> before = list.lamps();
    if (view.cut) list.NewView(static_cast<int>(++shot & 255u));
    list.Update(all[i].drawn, view.clip, view.pre, view.camera, view.seconds, settings);
    if (!view.cut) continue;
    std::vector<std::pair<float, std::string>> changes;
    const auto note = [&](const char* what, const Lamp& l, float was, float now) {
      char line[200];
      snprintf(line, sizeof(line), "    %s %s, reach %5.1f m, %9.1f -> %9.1f nits at a metre\n", what,
               l.spot_cos > -2 ? "spot " : "point", 0.01f / l.inv_radius, was, now);
      changes.emplace_back(-std::fabs(now - was), line);
    };
    for (const Lamp& l : list.lamps()) {
      const Lamp* was = Find(before, l);
      const bool marked =
          (l.marked & FF7RT_LAMP_CUT) != 0 && ((l.marked >> FF7RT_LAMP_SHOT_SHIFT) & 255u) == (shot & 255u);
      if (was == nullptr) note("came   ", l, 0, Bright(l));
      else if (marked) note("changed", l, Bright(*was), Bright(l));
    }
    for (const Lamp& l : before)
      if (Find(list.lamps(), l) == nullptr) note("went   ", l, Bright(l), 0);
    std::sort(changes.begin(), changes.end());
    printf("%.3f s, %s frame of a cut: %u changes counted, %zu lamps given\n", view.seconds - all[0].head.seconds,
           i > 0 && all[i - 1].head.cut ? "second" : "first", list.stats().cut, list.lamps().size());
    for (size_t k = 0; k < std::min<size_t>(changes.size(), 6); ++k) printf("%s", changes[k].second.c_str());
  }
  return 0;
}

// The lamps that tell the bounce cache of a change, by how many updates each did so for.
int Tells(const std::vector<Update>& all) {
  KeptList list;
  const Settings settings;
  struct Teller {
    Lamp lamp;
    uint32_t updates = 0, begun = 0;
    float least = 1e9f, most = 0;
    bool telling = false;
  };
  std::vector<Teller> tellers;
  uint32_t any = 0, shot = 0;
  for (const Update& u : all) {
    if (u.head.cut) list.NewView(static_cast<int>(++shot & 255u));
    list.Update(u.drawn, u.head.clip, u.head.pre, u.head.camera, u.head.seconds, settings);
    any += list.stats().telling > 0;
    for (const Lamp& l : list.given()) {
      auto t = std::find_if(tellers.begin(), tellers.end(), [&](const Teller& k) { return SameLight(k.lamp, l); });
      const bool tells = (l.marked & FF7RT_LAMP_TELLS) != 0;
      if (t == tellers.end()) {
        if (!tells) continue;
        t = tellers.insert(tellers.end(), Teller{l});
      }
      t->updates += tells;
      t->begun += tells && !t->telling;
      t->telling = tells;
      t->least = std::min(t->least, Bright(l)), t->most = std::max(t->most, Bright(l));
    }
  }
  std::sort(tellers.begin(), tellers.end(), [](const Teller& a, const Teller& b) { return a.updates > b.updates; });
  printf("%zu updates, a lamp telling in %u; %zu lamps ever did\n", all.size(), any, tellers.size());
  for (size_t i = 0; i < std::min<size_t>(tellers.size(), 12); ++i) {
    const Teller& t = tellers[i];
    printf("  %u updates, begun %u times: %s at %.0f %.0f %.0f, reach %.1f m, %.2f to %.2f cd\n", t.updates, t.begun,
           t.lamp.spot_cos > -2 ? "spot" : "point", t.lamp.position[0], t.lamp.position[1], t.lamp.position[2],
           0.01f / t.lamp.inv_radius, t.least, t.most);
  }
  return 0;
}

int Motion(const std::vector<Update>& all) {
  if (all.empty()) return 1;
  KeptList list;
  const Settings settings;
  size_t peak = 0, at = 0;
  uint32_t came = 0, moved = 0;
  Lamp brightest{};
  const auto report = [&] {
    const auto& v = all[at].head;
    printf("%7.2f s: %5u arrivals, %5u moves, peak %zu undrawn with %u drawn at %.3f s\n",
           all[at].head.seconds - all.front().head.seconds, came, moved, peak, v.count, v.seconds);
    if (peak) Print("brightest", v, brightest, "");
  };
  for (size_t i = 0; i < all.size(); ++i) {
    const auto& v = all[i].head;
    if (v.cut) {
      list.NewView();
      if (i && !all[i - 1].head.cut) {
        report();
        at = i;
        peak = came = moved = 0;
      }
    }
    list.Update(all[i].drawn, v.clip, v.pre, v.camera, v.seconds, settings);
    came += list.stats().came;
    moved += list.stats().moved;
    size_t off = 0;
    Lamp best{};
    for (const Lamp& l : list.given()) {
      if (!(l.marked & FF7RT_LAMP_NOT_DRAWN) || !(Bright(l) > 0)) continue;
      ++off;
      if (Bright(l) > Bright(best)) best = l;
    }
    if (off > peak) {
      peak = off;
      at = i;
      brightest = best;
    }
  }
  report();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool found = argc > 1 && std::strcmp(argv[1], "--found") == 0;
  if (argc < 2 || (found && argc != 4)) {
    printf("usage: lamps_replay.exe FOLDER [--every], --cuts|--tells|--motion FOLDER, or --found FOLDER WHITE\n");
    return 2;
  }
  if (found) {
    char* end = nullptr;
    const float white = std::strtof(argv[3], &end);
    if (!(white > 0) || !std::isfinite(white) || *end) return printf("WHITE must be positive and finite in nits\n"), 2;
    if (!fs::is_directory(argv[2])) return printf("no folder %s\n", argv[2]), 1;
    return FoundLight(Read(argv[2]), white);
  }
  if (argc > 2 && std::strcmp(argv[1], "--motion") == 0) return Motion(Read(argv[2]));
  if (argc > 2 && std::strcmp(argv[1], "--tells") == 0) return Tells(Read(argv[2]));
  if (argc > 2 && std::strcmp(argv[1], "--cuts") == 0) return Cuts(Read(argv[2]));
  const std::vector<Update> all = Read(argv[1]);
  const bool every = argc > 2 && std::strcmp(argv[2], "--every") == 0;
  if (all.empty()) return printf("no *.lamps in %s\n", argv[1]), 1;
  const double start = all[0].head.seconds;
  printf("%zu updates in %.1f s\n", all.size(), all.back().head.seconds - start);

  KeptList list;
  const Settings settings;
  size_t cuts = 0, kept_over = 0, seen_again = 0, went_out = 0;
  std::vector<Lamp> before;
  for (size_t i = 0; i < all.size(); ++i) {
    const Recorded& view = all[i].head;
    // (A cut's second frame may be called a new view too.)
    const bool cut = view.cut != 0 && !(i > 0 && all[i - 1].head.cut != 0);
    if (view.cut) list.NewView();
    list.Update(all[i].drawn, view.clip, view.pre, view.camera, view.seconds, settings);
    if (cut) {
      ++cuts;
      size_t end = i + 1;
      while (end < all.size() && (all[end].head.cut == 0 || end == i + 1)) ++end;
      std::vector<Lamp> kept;
      for (const Lamp& l : list.lamps())
        if ((l.marked & FF7RT_LAMP_NOT_DRAWN) != 0) kept.push_back(l);
      const Stats& s = list.stats();
      if (every || !kept.empty())
        printf("%.2f s, a shot of %.2f s: %u drawn, %u came; let go in view %u, with their shot %u; kept %zu\n",
               view.seconds - start, all[end - 1].head.seconds - view.seconds, s.drawn, s.came, s.dropped_in_view,
               s.dropped_shot, kept.size());
      kept_over += kept.size();
      for (const Lamp& l : kept) {
        // What became of it within the shot: drawn again (it was on), or let go once surely in view (it was not).
        KeptList on = list;
        char after[120] = "; not seen in the shot";
        for (size_t k = i + 1; k < end; ++k) {
          const Recorded& v = all[k].head;
          const double later = v.seconds - view.seconds;
          if (Find(all[k].drawn, l) != nullptr) {
            snprintf(after, sizeof(after), "; ON: drawn %.2f s later", later);
            ++seen_again;
            break;
          }
          if (v.cut) on.NewView();
          on.Update(all[k].drawn, v.clip, v.pre, v.camera, v.seconds, settings);
          if (Find(on.lamps(), l) == nullptr) {
            snprintf(after, sizeof(after), "; OFF: let go %.2f s later", later);
            ++went_out;
            break;
          }
        }
        Print("kept", view, l, after);
      }
    }
  }
  printf("%zu cuts; %zu lamps kept over them: %zu drawn again in the shot, %zu let go in it\n", cuts, kept_over,
         seen_again, went_out);

  // The engine's bound: at each frame where a lamp stops being drawn or is drawn again within a shot, between two
  // stretches it is drawn in, how far its bound reaches into the view on both sides.
  std::vector<float> in_drawn, in_not;
  size_t drawn_out = 0, drawn_all = 0;
  float worst = 0;
  for (size_t i = 0; i < all.size(); ++i)
    for (const Lamp& l : all[i].drawn) {
      float centre[3], radius;
      GameSphere(l, centre, &radius);
      ++drawn_all;
      if (SphereInView(all[i].head.clip, all[i].head.pre, centre, radius)) continue;
      ++drawn_out;
      worst = std::min(worst, ReachOf(all[i].head, l, true));
    }
  for (size_t i = 1; i < all.size(); ++i) {
    if (all[i].head.cut != 0) continue;
    for (const Lamp& l : all[i - 1].drawn) {
      if (Find(all[i].drawn, l) != nullptr) continue;
      // Drawn again before the next cut?
      size_t k = i + 1;
      while (k < all.size() && all[k].head.cut == 0 && Find(all[k].drawn, l) == nullptr) ++k;
      if (k >= all.size() || all[k].head.cut != 0) continue;
      in_drawn.push_back(ReachOf(all[i - 1].head, l, true));
      in_not.push_back(ReachOf(all[i].head, l, true));
      in_not.push_back(ReachOf(all[k - 1].head, l, true));
      in_drawn.push_back(ReachOf(all[k].head, l, true));
    }
  }
  const auto range = [](std::vector<float>& v) {
    std::sort(v.begin(), v.end());
    if (v.empty()) return printf("none\n");
    return printf("%.1f, %.1f, %.1f, %.1f, %.1f cm (least, 5%%, median, 95%%, most of %zu)\n", v.front(),
                  v[v.size() / 20], v[v.size() / 2], v[v.size() * 19 / 20], v.back(), v.size());
  };
  printf("the game's bound: %zu of %zu lamps drawn have it out of the view (the farthest %.1f cm)\n", drawn_out,
         drawn_all, -worst);
  printf("  where a lamp leaves the view and comes back within a shot, the bound reaches into the view, drawn: ");
  range(in_drawn);
  printf("  and not drawn: ");
  range(in_not);
  return 0;
}
