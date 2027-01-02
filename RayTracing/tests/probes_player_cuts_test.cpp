// The light in the second after a cut, on a real view (docs/recon.md, "People's light after a cut"). A cut has the
// probes and the bounce cache begin again, and what has just begun is the luck of a few rays. On the walls that is
// grain, which Ray Reconstruction takes for what it is. People, their clothes and swords, doors and whatever else the
// game moves take their distant light from a few probes (far_light.hlsli), without any grain: an arm or a door stood in
// a light of its own, half or twice what it should be, and in another some frames on. The same view is cut to again and
// again, and each tile of the picture is held to its own settled light: how bright it is, how much of it stands out and
// how much its light moves from frame to frame, in the whole picture and in its steady tiles, which are those people's.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <execution>
#include <fstream>
#include <numeric>
#include <string>
#include <vector>

#include "gpu/compute.hpp"
#include "lamps/lamp_marks.h"
#include "player_measures.hpp"
#include "probes_test.hpp"
#include "textures.hpp"
#include "water/reflections.hpp"

namespace ff7rt::probes_test {
namespace {

constexpr uint32_t kTile = 32;  // pixels
// The frames after a cut that a row of the report takes, from one to the next.
constexpr uint32_t kFrom[] = {0, 1, 4, 12, 28, 60};
constexpr size_t kRows = std::size(kFrom) - 1;
constexpr uint32_t kFrames = kFrom[kRows];
constexpr uint32_t kSettles = 512,
                   kLooks = 6;    // frames before the settled light is taken, and shots' lengths it is over
constexpr double kSteady = 0.02;  // a steady tile moves by less than this from frame to frame

// GPU time between two points of a command list, read once the list has run.
class Span {
 public:
  explicit Span(Context& ctx) {
    const D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    ctx.gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap_));
    data_.Attach(compute::MakeBuffer(ctx.gpu.device, D3D12_HEAP_TYPE_READBACK, 16, D3D12_RESOURCE_FLAG_NONE,
                                     D3D12_RESOURCE_STATE_COPY_DEST));
    ctx.gpu.queue()->GetTimestampFrequency(&ticks_);
  }
  explicit operator bool() const { return heap_ && data_ && ticks_ != 0; }
  void Begin(ID3D12GraphicsCommandList* list) { list->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0); }
  void End(ID3D12GraphicsCommandList* list) {
    list->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
    list->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, data_.Get(), 0);
  }
  void Read() {
    void* at = nullptr;
    if (FAILED(data_->Map(0, nullptr, &at))) return;
    uint64_t when[2];
    std::memcpy(when, at, sizeof(when));
    data_->Unmap(0, nullptr);
    ms_.push_back(1e3 * static_cast<double>(when[1] - when[0]) / static_cast<double>(ticks_));
  }
  double Middle() const { return Percentile(ms_, 0.5); }

 private:
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_;
  Microsoft::WRL::ComPtr<ID3D12Resource> data_;
  uint64_t ticks_ = 0;
  std::vector<double> ms_;
};

using Tiles = std::vector<double>;  // a frame's light, nits a tile

// Tiles against their settled light, over a row's frames.
struct Row {
  std::vector<double> ratios;
  double light = 0, settled = 0, steps = 0, stepped = 0;
  double cuts = 0;

  double Level() const { return light / std::max(settled, 1e-9); }
  // The tiles a cut that have more than `over` times their light, or less than one part in `over` of it.
  double Past(double over) const {
    return static_cast<double>(std::count_if(ratios.begin(), ratios.end(), [&](double v) { return v > over; })) /
           std::max(cuts, 1.0);
  }
  double Under(double over) const {
    return static_cast<double>(std::count_if(ratios.begin(), ratios.end(), [&](double v) { return v < 1 / over; })) /
           std::max(cuts, 1.0);
  }
  double Moves() const { return std::sqrt(steps / std::max(stepped, 1.0)); }  // from frame to frame, a share of it
};
using Rows = Row[kRows];

// A shot's kFrames frames from `from` on.
void Add(const std::vector<Tiles>& frames, size_t from, const Tiles& settled, const std::vector<uint32_t>& tiles,
         Rows& rows) {
  for (size_t r = 0; r < kRows; ++r) {
    for (const uint32_t t : tiles) {
      double light = 0;
      for (uint32_t f = kFrom[r]; f < kFrom[r + 1]; ++f) {
        light += frames[from + f][t] / (kFrom[r + 1] - kFrom[r]);
        if (f == 0) continue;
        const double step = (frames[from + f][t] - frames[from + f - 1][t]) / settled[t];
        rows[r].steps += step * step;
        ++rows[r].stepped;
      }
      rows[r].light += light;
      rows[r].settled += settled[t];
      rows[r].ratios.push_back(light / settled[t]);
    }
    ++rows[r].cuts;
  }
}

void Print(const char* what, const Rows& rows) {
  std::printf("%s\n", what);
  for (size_t r = 0; r < kRows; ++r)
    std::printf(
        "  frames %2u to %2u: %.3f of their light; past 1.25x %6.1f, 1.5x %5.1f, 2x %4.1f; under it %6.1f, %5.1f, "
        "%4.1f; the most %.2fx; from frame to frame %.1f%%\n",
        kFrom[r], kFrom[r + 1] - 1, rows[r].Level(), rows[r].Past(1.25), rows[r].Past(1.5), rows[r].Past(2),
        rows[r].Under(1.25), rows[r].Under(1.5), rows[r].Under(2),
        rows[r].ratios.empty() ? 0.0 : *std::max_element(rows[r].ratios.begin(), rows[r].ratios.end()),
        100 * rows[r].Moves());
}

// What a cut may do to the steady tiles, a row of frames each: the share of them more than 1.25x off their light either
// way, and how much they move from frame to frame.
struct Marks {
  double off[kRows], moves[kRows];
};
// Where the day's light, which a cut to other lamps leaves in the probes, is most of it.
constexpr Marks kByDay = {{0.02, 0.02, 0.02, 0.02, 0.02}, {1, 0.05, 0.025, 0.025, 0.025}};
// Where all of it is begun again. (With no updates of their own for the probes asked: 0.79 0.85 0.62 0.53 0.14 of the
// tiles in another place, moving by 28, 19, 13 and 7%; 0.58 0.42 0.20 0.10 0.05 by lamps alone, by 15, 11, 6 and 4%.)
constexpr Marks kAnew = {{0.40, 0.20, 0.08, 0.08, 0.08}, {1, 0.20, 0.12, 0.06, 0.035}};

struct Arm {
  const char* name;
  probes::IndirectMode mode;
  bool elsewhere;     // a cut to a place that nothing is held of yet; else to other lamps in the same place
  uint32_t day_part;  // 2: the lamps' light alone, as at night (probes::Settings)
  const Marks& marks;
};
constexpr Arm kArms[] = {
    {"path tracing, a cut to other lamps", probes::IndirectMode::kPath, false, 0, kByDay},
    {"path tracing, a cut to another place", probes::IndirectMode::kPath, true, 0, kAnew},
    {"ray tracing, a cut to other lamps", probes::IndirectMode::kRt, false, 0, kByDay},
    {"path tracing, a cut to other lamps, their light alone", probes::IndirectMode::kPath, false, 2, kAnew},
};

// Alternate two disjoint spectra. Light in the channels just switched off can only come from history
// (or a non-lamp source, measured in the settled controls). Keep the fixtures and their relative powers.
std::vector<lamps::Lamp> Switched(const std::vector<lamps::Lamp>& source, bool blue) {
  std::vector<lamps::Lamp> result = source;
  for (auto& lamp : result) {
    float* c = lamp.color;
    const float power = static_cast<float>(Luminance(c[0], c[1], c[2]));
    c[0] = c[1] = blue ? 0 : power;
    c[2] = blue ? 4 * power : 0;
  }
  return result;
}

// Each target light needs its own steady reference, including when the cuts to them alternate.
struct Series {
  std::string name;
  std::ofstream recording;
  std::vector<lamps::Lamp> drawn;
  Tiles settled;
  std::vector<uint32_t> lit, steady;
  Rows still, after, still_steady, after_steady;
  double mean = 0;

  void Settle(const std::vector<Tiles>& seen) {
    settled.resize(seen.front().size());
    Tiles steps(settled.size());
    for (size_t f = 0; f < seen.size(); ++f)
      for (size_t t = 0; t < settled.size(); ++t) {
        settled[t] += seen[f][t] / static_cast<double>(seen.size());
        if (f != 0) steps[t] += (seen[f][t] - seen[f - 1][t]) * (seen[f][t] - seen[f - 1][t]);
      }
    mean =
        std::accumulate(settled.begin(), settled.end(), 0.0) / static_cast<double>(std::max<size_t>(settled.size(), 1));
    for (uint32_t t = 0; t < settled.size(); ++t) {
      if (settled[t] <= 0.02 * mean) continue;
      lit.push_back(t);
      if (std::sqrt(steps[t] / static_cast<double>(seen.size() - 1)) < kSteady * settled[t]) steady.push_back(t);
    }
    for (uint32_t i = 0; i < kLooks; ++i) {
      Add(seen, size_t{i} * kFrames, settled, lit, still);
      Add(seen, size_t{i} * kFrames, settled, steady, still_steady);
    }
  }

  void Report(Context& ctx, const Arm& arm) {
    std::printf("The light after a cut, %s: %.4g nits settled, %zu tiles of %u pixels, %zu of them steady\n",
                name.c_str(), mean, lit.size(), kTile, steady.size());
    Print(" All tiles, no cut:", still);
    Print(" All tiles, after a cut:", after);
    Print(" The steady ones, no cut:", still_steady);
    Print(" The steady ones, after a cut:", after_steady);
    ctx.check(!steady.empty() && steady.size() >= lit.size() / 20, name + ": nobody in the view: no test");
    for (size_t r = 0; r < kRows; ++r) {
      const std::string frames = std::to_string(kFrom[r]) + " to " + std::to_string(kFrom[r + 1] - 1);
      const double off = (after_steady[r].Past(1.25) + after_steady[r].Under(1.25)) /
                         static_cast<double>(std::max<size_t>(steady.size(), 1));
      ctx.check(off < arm.marks.off[r] && std::abs(after_steady[r].Level() - 1) < 0.1,
                name + ": people stand in another light in frames " + frames);
      ctx.check(after_steady[r].Moves() < arm.marks.moves[r], name + ": people's light flickers in frames " + frames);
      ctx.check(std::abs(after[r].Level() - 1) < (r == 0 ? 0.1 : 0.05),
                name + ": the picture is brighter or darker in frames " + frames);
    }
  }
};

}  // namespace

void RunPlayerCuts(Context& ctx, uint32_t cuts, CutCase which) {
  const bool moving = which == CutCase::kMoving;
  if (moving && !ctx.moving_set) {
    ctx.check(false, "the moving cut test needs a captured moving set");
    return;
  }
  const bool switching = which == CutCase::kSwitch;
  if ((which == CutCase::kLamps || which == CutCase::kNight || switching) && ctx.day_lamps.empty()) {
    ctx.check(false, "the cut to other lamps needs a capture with lamps");
    return;
  }
  auto& sample = ctx.scene.sample;
  size_t slot = sample.uav_count();
  for (size_t u = 0; u < sample.uav_count(); ++u)
    if (sample.UavParam(u) == ctx.pu && sample.UavSlot(u) == ctx.su) slot = u;
  Span update(ctx), asked(ctx), asked_after(ctx);
  if (slot == sample.uav_count() || !update || !asked || !asked_after ||
      !reflections::Initialize(ctx.gpu.device, ctx.width, ctx.height, &ctx.error)) {
    ctx.check(false, "the light after a cut: no start: " + ctx.error);
    return;
  }
  const uint32_t across = ctx.width / kTile, down = ctx.height / kTile;
  // In the cabin even the walls are moving geometry. Few tiles meet the still-room noise criterion.
  // Measure the whole picture and the same marked materials in each frame instead.
  using Levels = std::array<double, kKinds>;
  const auto kinds = moving ? MarkCutView(ctx) : std::vector<uint8_t>();
  if (moving && kinds.empty()) return;
  Levels totals[3]{};  // first frame, second frame, uncut
  uint32_t observed[3]{};
  uint32_t clock = 71000 + ctx.pt_seed;
  ctx.frame += ctx.pt_seed;
  // CUT2 is a row-major grid of (Y, R, G, B) doubles per frame. Keep CUT1's per-pixel luminance calculation
  // for direct comparisons. The first kLooks shots are uncut controls.
  lamps::KeptList kept;
  std::vector<double> asked_probes, asked_later;
  // One frame of the view, `since` a cut (0: its first): each tile's light. None: it could not be recorded.
  const auto frame = [&](const Arm& arm, Series& target, uint32_t since, bool save = true) {
    auto& recording = target.recording;
    Tiles tiles;
    const auto at_once = [&](const float camera[3], Span* span) {
      ctx.gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &ctx.scene.heap);
        probes::RecordBegin(list);
        if (span != nullptr) span->Begin(list);
        probes::RecordUpdateAtOnce(list, ctx.in, camera, ctx.frame++, ctx.game_schedule, ctx.lamp_address,
                                   ctx.lamp_count);
        if (span != nullptr) span->End(list);
        probes::RecordEnd(list);
      });
      if (span != nullptr) span->Read();
    };
    if (switching) {
      // Let the same kept list as in play produce the change marks and affected box. No lamp moves,
      // disappears or enters the frustum in this test. The clip matrix is immaterial.
      const float clip[16] = {};
      if (since == 0) kept.NewView(probes::NextShot());
      kept.Update(target.drawn, clip, ctx.pre, ctx.camera, clock / 60.0, lamps::Settings{});
      const auto& given = kept.given();
      ctx.lamp_count = static_cast<uint32_t>(given.size());
      ctx.lamp_address = probes::UploadLamps(given.data(), ctx.lamp_count);
      if (ctx.lamp_address == 0 || (since == 0 && (kept.stats().cut == 0 || kept.stats().cut != target.drawn.size()))) {
        ctx.error = "expected every lamp to change at the cut";
        return tiles;
      }
    }
    ctx.game_schedule.eye_share = probes::EyeShare(since, 1.0 / 60);
    // The scene checks before this replay lit the probes with daylight. Start each reference from
    // empty cells and an empty bounce cache. Preserve both across all recorded lamp switches.
    const bool elsewhere = arm.elsewhere || (switching && !save);
    if (since == 0) {
      if (!switching) {
        const auto shot = static_cast<uint32_t>(probes::NextShot());
        std::vector<lamps::Lamp> marked = ctx.day_lamps;
        for (lamps::Lamp& lamp : marked) lamp.marked |= FF7RT_LAMP_CUT | shot << FF7RT_LAMP_SHOT_SHIFT;
        ctx.lamp_count = static_cast<uint32_t>(marked.size());
        ctx.lamp_address = ctx.lamp_count != 0 ? probes::UploadLamps(marked.data(), ctx.lamp_count) : 0;
      }
      if (switching && !elsewhere) {
        probes::NewShot(kept.stats().cut_low, kept.stats().cut_high);
      } else {
        const float low[3] = {-1e9f, -1e9f, -1e9f}, high[3] = {1e9f, 1e9f, 1e9f};
        probes::NewShot(low, high);
      }
      const float far_off[3] = {ctx.camera[0] + 1e5f, ctx.camera[1], ctx.camera[2]};
      if (elsewhere) at_once(far_off, nullptr);
      at_once(ctx.camera, &update);
    } else {
      ctx.update(ctx.game_schedule, 1, ctx.camera);
    }
    gi::LightInputs in = ctx.game_in;
    in.frame = clock++;
    Span& own = since == 0 ? asked : asked_after;
    bool recorded = false;
    if (!sample.Run(sample.shader(), nullptr, &ctx.error,
                    [&](ID3D12GraphicsCommandList* list) {
                      probes::RecordBegin(list);
                      own.Begin(list);
                      probes::RecordUpdateAsked(list, in);
                      own.End(list);
                      probes::RecordBounceCache(list, in, since == 0 && elsewhere);
                      recorded = probes::RecordPathIndirect(list, in, 1, reflections::Buffer()->GetGPUVirtualAddress(),
                                                            true, true, 0, false, 1, ctx.pt_test_bits, since, arm.mode);
                      probes::RecordEnd(list);
                    }) ||
        !recorded)
      return tiles;
    if (since <= probes::kAskedFrames) {
      own.Read();
      uint32_t count = 0;
      std::memcpy(&count, ctx.gpu.Read(probes::StateBuffer(), 16, probes::kAskedAt).data(), sizeof(count));
      (since == 0 ? asked_probes : asked_later).push_back(count);
    }
    if (moving && since < 2) {
      uint32_t cells[2]{};
      const auto header = ctx.gpu.Read(probes::StateBuffer(), 16, probes::kMovingAt);
      if (header.size() < sizeof(cells)) return tiles;
      std::memcpy(cells, header.data(), sizeof(cells));
      ctx.check(cells[0] > 0 && cells[1] <= cells[0] && (cells[1] != 0) == (since == 0),
                "cell preparation must cover the first frame only");
    }
    const std::vector<uint8_t> output = sample.UavTexels(slot);
    if (output.size() < size_t{sample.width()} * ctx.height * 8) return tiles;
    tiles.assign(size_t{across} * down, 0.0);
    std::vector<double> color(save && recording.is_open() ? tiles.size() * 4 : 0);
    std::vector<Levels> per_tile(moving && save && (since < 2 || since >= kFrames) ? tiles.size() : 0);
    std::vector<uint32_t> each(tiles.size());
    std::iota(each.begin(), each.end(), 0u);
    std::for_each(std::execution::par, each.begin(), each.end(), [&](uint32_t t) {
      const size_t left = size_t{t % across} * kTile, top = size_t{t / across} * kTile;
      double sum = 0, red = 0, green = 0, blue = 0;
      for (size_t y = top; y < top + kTile; ++y)
        for (size_t x = left; x < left + kTile; ++x) {
          uint16_t half[4];
          std::memcpy(half, output.data() + (y * sample.width() + x) * 8, sizeof(half));
          const float r = test::HalfToFloat(half[0]), g = test::HalfToFloat(half[1]), b = test::HalfToFloat(half[2]);
          const double luma = Luminance(r, g, b);
          sum += luma;
          if (!per_tile.empty()) per_tile[t][kinds[y * ctx.width + x]] += luma;
          red += r;
          green += g;
          blue += b;
        }
      const double scale = double{kTile} * kTile * ctx.pre_exposure;
      tiles[t] = sum / scale;
      if (!color.empty()) {
        color[4 * t] = tiles[t];
        color[4 * t + 1] = red / scale;
        color[4 * t + 2] = green / scale;
        color[4 * t + 3] = blue / scale;
      }
    });
    if (std::any_of(tiles.begin(), tiles.end(), [](double v) { return !std::isfinite(v); })) {
      ctx.error = "nonfinite light in the cut replay";
      return Tiles{};
    }
    if (!per_tile.empty()) {
      const uint32_t at = std::min(since, 2u);
      for (const auto& group : per_tile)
        for (uint32_t k = 0; k < kKinds; ++k) totals[at][k] += group[k];
      ++observed[at];
    }
    if (!color.empty())
      recording.write(reinterpret_cast<const char*>(color.data()),
                      static_cast<std::streamsize>(color.size() * sizeof(double)));
    return tiles;
  };
  probes::SetBounceCache(true, true);
  for (const Arm& arm : kArms) {
    if (which != CutCase::kAll) {
      if (arm.mode != probes::IndirectMode::kPath || arm.elsewhere != (which == CutCase::kPlace || moving)) continue;
      if ((arm.day_part == 2) != (which == CutCase::kNight || switching)) continue;
    }
    ctx.game_schedule.day_part = arm.day_part;
    const uint32_t targets = switching ? 2 : 1;
    Series series[2];
    bool whole = true;
    // End the controls with blue lit. Each recorded pair switches to warm first and then back to blue.
    for (uint32_t i = 0; i < targets && whole; ++i) {
      Series& s = series[i];
      s.name = arm.name;
      if (switching) {
        s.drawn = Switched(ctx.day_lamps, i != 0);
        s.name += i == 0 ? ", to warm" : ", to blue";
      }
      if (which != CutCase::kAll && !ctx.images.empty()) {
        const std::string kind = switching                  ? (i == 0 ? "warm" : "blue")
                                 : moving                   ? "moving"
                                 : which == CutCase::kPlace ? "place"
                                 : which == CutCase::kNight ? "night"
                                                            : "lamps";
        s.recording.open(ctx.images + (switching ? "_" + kind : "") + "_cuts.bin", std::ios::binary);
        s.recording << "CUT2 " << kind << ' ' << kTile << ' ' << across << ' ' << down << ' ' << kFrames << ' '
                    << kLooks << ' ' << cuts << ' ' << ctx.pt_seed << '\n';
        if (!s.recording) {
          ctx.error = "could not create the cut recording";
          whole = false;
          break;
        }
      }
      probes::LightChanged();  // only before the uncut controls, never between the shots under test
      const uint32_t settle = switching ? std::max(kSettles, lamps::Settings{}.mark_updates) : kSettles;
      for (uint32_t f = 0; f < settle && whole; ++f)
        whole = frame(arm, s, switching ? f : 100, false).size() == size_t{across} * down;
      std::vector<Tiles> seen;
      for (uint32_t f = 0; f < kLooks * kFrames && whole; ++f) {
        seen.push_back(frame(arm, s, 100));
        whole = seen.back().size() == size_t{across} * down;
      }
      if (whole) s.Settle(seen);
    }
    for (uint32_t c = 0; c < cuts && whole; ++c) {
      for (uint32_t i = 0; i < targets && whole; ++i) {
        Series& s = series[i];
        std::vector<Tiles> shot;
        for (uint32_t f = 0; f < kFrames && whole; ++f) {
          shot.push_back(frame(arm, s, f));
          whole = shot.back().size() == s.settled.size();
        }
        if (!whole) break;
        Add(shot, 0, s.settled, s.lit, s.after);
        Add(shot, 0, s.settled, s.steady, s.after_steady);
      }
    }
    if (!whole) {
      ctx.check(false, std::string(arm.name) + " not recorded: " + ctx.error);
      break;
    }
    for (uint32_t i = 0; i < targets; ++i) {
      Series& s = series[i];
      if (s.recording.is_open()) {
        s.recording.close();
        ctx.check(static_cast<bool>(s.recording), "could not finish writing the cut recording");
      }
      if (!moving) {
        s.Report(ctx, arm);
        continue;
      }
      Print("Moving set, after a cut", s.after);
      if (!observed[2] || observed[0] != cuts || observed[1] != cuts) {
        ctx.check(false, "missing moving-set frames");
        break;
      }
      for (uint32_t f = 0; f < 3; ++f)
        for (double& value : totals[f]) value /= observed[f];
      const auto mean = [&](uint32_t f) { return std::accumulate(totals[f].begin(), totals[f].end(), 0.0); };
      for (uint32_t f = 0; f < 2; ++f) {
        const auto ratio = [&](Kind k) { return totals[f][k] / std::max(1e-9, totals[2][k]); };
        const double level = mean(f) / std::max(1e-9, mean(2));
        std::printf("Moving set frame %u of settled light: all %.4f, skin %.4f, hair %.4f, bright surfaces %.4f\n",
                    f + 1, level, ratio(kSkin), ratio(kHair), ratio(kBright));
        ctx.check(std::abs(level - 1) < 0.05, "moving-set light outside 5 percent of the settled picture");
        ctx.check(std::abs(ratio(kSkin) - 1) < 0.10 && std::abs(ratio(kHair) - 1) < 0.10 &&
                      std::abs(ratio(kBright) - 1) < 0.10,
                  "moving-set skin, hair or bright surfaces outside 10 percent of settled light");
      }
    }
  }
  std::printf(
      "A cut's update at once %.2f ms, the %.0f asked probes' own (at most %.0f) %.2f ms with it, and %.0f a frame "
      "after it %.2f ms\n",
      update.Middle(), Percentile(asked_probes, 0.5), Percentile(asked_probes, 1.0), asked.Middle(),
      Percentile(asked_later, 0.5), asked_after.Middle());
  ctx.game_schedule.day_part = 0;
  ctx.game_schedule.eye_share = probes::EyeShare(1000, 1.0 / 60);
  probes::SetBounceCache(false);
  reflections::Shutdown();
}

}  // namespace ff7rt::probes_test
