// The bounced light of one view got in several ways, in one process: with a part of it switched off, or by other code
// than the build's (tools/shader_variants.py). How each way's light compares with a reference's, by what is lit and
// tile by tile, how much it strays from frame to frame, and what it takes, timed by turns.
//
// The build's own check is of what stands for more rays (docs/recon.md). "The light on what moves": neither the bounce
// cache nor the probes know a character, a prop or the set of a ride, so a ray's hit on one paid for its own light: a
// ray to the sun, one to a lamp, one to a glow light and one on. The moving cells (moving_cells.hlsli) keep that light
// in the thing's own space, and must be as bright as the rays they stand for, and no noisier. Compare the
// independent rays in play against explicit runs of the earlier shared-ray shader as well.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "gpu/compute.hpp"
#include "own_rays.hpp"
#include "player_measures.hpp"
#include "probes_test.hpp"
#include "textures.hpp"
#include "water/reflections.hpp"

namespace ff7rt::probes_test {
namespace {

constexpr uint32_t kTile = 16;   // pixels
constexpr uint32_t kWarm = 96;   // frames a way runs before its light is taken
constexpr uint32_t kSettle = 6;  // and before it is timed, each time its turn comes

// A number in a file, or `none` where there is no such file.
uint32_t NumberIn(const std::filesystem::path& file, uint32_t none) {
  const std::vector<uint8_t> bytes = test::ReadFile(file);
  if (bytes.empty()) return none;
  return static_cast<uint32_t>(std::strtoul(std::string(bytes.begin(), bytes.end()).c_str(), nullptr, 10));
}

// A way to get the light: probes::SetBounceTest's bits, probes::SetSceneryPairs, and other code for some of its passes.
class Way {
 public:
  explicit Way(std::string name, uint32_t bounce_test = 0, uint32_t pairs = test::kPairs)
      : name(std::move(name)), bounce_test_(bounce_test), pairs_(pairs) {}

  // A folder of tools/shader_variants.py: <a pass's symbol>.dxil each, bounce_test.txt and pairs.txt.
  bool Load(Context& ctx, const std::filesystem::path& folder) {
    bounce_test_ = NumberIn(folder / "bounce_test.txt", bounce_test_);
    pairs_ = NumberIn(folder / "pairs.txt", pairs_);
    for (const auto& file : std::filesystem::directory_iterator(folder)) {
      if (file.path().extension() != ".dxil") continue;
      const std::string pass = file.path().stem().string();
      const std::vector<uint8_t> code = test::ReadFile(file.path());
      ID3D12PipelineState** own = probes::PassPipeline(pass);
      if (own == nullptr) {
        ctx.error = "no pass " + pass;
        return false;
      }
      Microsoft::WRL::ComPtr<ID3D12PipelineState> made;
      made.Attach(compute::MakePipeline(ctx.gpu.device, probes::RootSignature(), code.data(), code.size(), pass.c_str(),
                                        &ctx.error));
      if (!made) return false;
      passes_.emplace_back(own, std::move(made));
    }
    return true;
  }

  // The passes' code with this way's in the build's place, and back.
  void Take() {
    probes::SetBounceTest(bounce_test_);
    probes::SetSceneryPairs(pairs_);
    Swap();
  }
  void Leave() {
    Swap();
    probes::SetBounceTest(0);
    probes::SetSceneryPairs(test::kPairs);
  }

  std::string name;

 private:
  void Swap() {
    for (auto& [own, mine] : passes_) {
      ID3D12PipelineState* theirs = std::exchange(*own, mine.Detach());
      mine.Attach(theirs);
    }
  }
  uint32_t bounce_test_, pairs_;
  std::vector<std::pair<ID3D12PipelineState**, Microsoft::WRL::ComPtr<ID3D12PipelineState>>> passes_;
};

// A frame of the player's mode that --rr-form names, ray tracing's Performance without it.
bool Frame(Context& ctx, uint32_t number, Timings* timings = nullptr) {
  const bool path = ctx.rr_form.starts_with("pt"), high = ctx.rr_form.ends_with("q");
  const auto mode = path   ? probes::IndirectMode::kPath
                    : high ? probes::IndirectMode::kRtGlossyQuality
                           : probes::IndirectMode::kRt;
  auto& sample = ctx.scene.sample;
  ctx.update(ctx.game_schedule, 1, ctx.camera);
  gi::LightInputs in = ctx.game_in;
  in.frame = number;
  bool recorded = false;
  return sample.Run(sample.shader(), nullptr, &ctx.error, [&](ID3D12GraphicsCommandList* list) {
    probes::RecordBegin(list);
    if (timings != nullptr) timings->Begin(list);
    probes::RecordBounceCache(list, in, false);
    if (timings != nullptr) timings->Mark();
    recorded = probes::RecordPathIndirect(list, in, high ? 2 : 1, reflections::Buffer()->GetGPUVirtualAddress(), true,
                                          true, 0, false, high ? 2 : 1, ctx.pt_test_bits, 100, mode,
                                          timings != nullptr ? &Timings::Extra : nullptr, timings);
    if (timings != nullptr) timings->Mark();
    probes::RecordEnd(list);
  }) && recorded;
}

// How far a pixel strays together with those near it from one frame to the next: 0, each on its own; half, each as one
// with one other. Ray Reconstruction takes a bright pixel for noise, but keeps two within some four pixels of each
// other (docs/recon.md, "Two pixels, one ray").
class Nearby {
 public:
  Nearby(uint32_t width, uint32_t height) : width_(width), height_(height), step_(size_t{width} * height) {}
  void Add(const std::vector<float>& light) {
    if (!before_.empty()) {
      for (size_t p = 0; p < step_.size(); ++p) step_[p] = light[p] - before_[p];
      const int reach = kReach, width = static_cast<int>(width_), height = static_cast<int>(height_);
      for (int y = 0; y + reach < height; y += 5)  // (a row in five: enough, and quick)
        for (int x = reach; x + reach < width; ++x) {
          const float* const p = &step_[size_t{static_cast<uint32_t>(y)} * width_ + static_cast<uint32_t>(x)];
          float beside = 0;
          for (int dy = 0; dy <= reach; ++dy)
            for (int dx = dy == 0 ? 1 : -reach; dx <= reach; ++dx) beside += p[ptrdiff_t{dy} * width + dx];
          together_ += double{*p} * beside;
          each_ += double{*p} * *p;
        }
    }
    before_ = light;
  }
  double Share() const { return each_ > 0 ? together_ / each_ : 0; }

 private:
  static constexpr int kReach = 4;
  uint32_t width_, height_;
  std::vector<float> before_, step_;
  double together_ = 0, each_ = 0;
};

// A way's light on the view.
struct Light {
  explicit Light(const Context& ctx, const std::vector<uint8_t>& kinds)
      : strays(kinds, ctx.width, ctx.height), nearby(ctx.width, ctx.height), sum(ctx.pixels) {}
  KindNoise strays;
  Nearby nearby;
  std::vector<double> sum;     // nits a pixel, over the frames
  double cells = 0;            // of what moves, lit a frame
  float most = 0;              // the brightest pixel of any frame
  double early = 0, late = 0;  // the picture's light over the first and the last quarter of the frames: kept samples
                               // that feed on themselves drift
};

bool Measure(Context& ctx, size_t slot, Way& way, uint32_t frames, uint32_t* clock, Light* light) {
  auto& sample = ctx.scene.sample;
  std::vector<float> level(ctx.pixels);
  bool ok = true;
  way.Take();
  for (uint32_t f = 0; ok && f < kWarm + frames; ++f, ++*clock) {
    ok = Frame(ctx, *clock);
    if (!ok || f < kWarm) continue;
    uint32_t count = 0;
    std::memcpy(&count, ctx.gpu.Read(probes::StateBuffer(), 16, probes::kMovingAt).data(), sizeof(count));
    light->cells += double(count) / frames;
    const std::vector<uint8_t> output = sample.UavTexels(slot);
    ok = output.size() >= size_t{sample.width()} * ctx.height * 8;
    for (uint32_t y = 0; ok && y < ctx.height; ++y)
      for (uint32_t x = 0; x < ctx.width; ++x) {
        uint16_t half[4];
        std::memcpy(half, output.data() + (size_t{y} * sample.width() + x) * 8, sizeof(half));
        const double nits =
            Luminance(test::HalfToFloat(half[0]), test::HalfToFloat(half[1]), test::HalfToFloat(half[2])) /
            ctx.pre_exposure;
        const size_t p = size_t{y} * ctx.width + x;
        level[p] = std::isfinite(nits) ? static_cast<float>(nits) : 0.0f;
        light->sum[p] += level[p];
        light->most = std::max(light->most, level[p]);
        if (f - kWarm < frames / 4) light->early += level[p];
        if (f - kWarm >= frames - frames / 4) light->late += level[p];
      }
    light->strays.Add(level);
    light->nearby.Add(level);
  }
  way.Leave();
  if (!ok) ctx.check(false, "the light was not recorded, " + way.name + ": " + ctx.error);
  return ok;
}

// How far apart tiles are, as shares of their light.
struct Apart {
  double squares = 0, tenth = 0, quarter = 0;
  size_t n = 0;
  void Add(double v) {
    squares += v * v;
    tenth += std::abs(v) > 0.1;
    quarter += std::abs(v) > 0.25;
    ++n;
  }
  double Mean(double sum) const { return sum / static_cast<double>(std::max<size_t>(n, 1)); }
};

struct Verdict {
  double off = 0;      // the kind whose brightness is farthest from the reference's: how far
  double noisier = 0;  // the kind whose pixels stray the most more: how many times the reference's
  double blocks = 0;   // and that whose blocks of 8 x 8 do
  double apart = 0;    // the tiles, beside the noise
  double nearby = 0;   // increase in the magnitude of the signed neighbourhood correlation
};

// A way's light against the reference's, which two runs give: what those are apart is noise.
Verdict Compare(const Context& ctx, const std::vector<uint8_t>& kinds, const char* name, const Light& light,
                const Light& reference, const Light& again) {
  Verdict verdict;
  const auto of = [&](size_t p) { return (reference.sum[p] + again.sum[p]) * 0.5; };
  std::printf("Light of %s, %.0f cells of what moves asked for in a frame:\n", name, light.cells);
  static constexpr const char* kNames[kKinds] = {"the rest", "skin", "eyes", "hair", "strands and fur", "bright"};
  double whole = 0;
  for (int k = 0; k < kKinds; ++k) {
    double with = 0, without = 0, between = 0;
    size_t n = 0;
    for (size_t p = 0; p < ctx.pixels; ++p) {
      if (kinds[p] != k) continue;
      with += light.sum[p];
      without += of(p);
      between += again.sum[p] - reference.sum[p];
      ++n;
    }
    whole += without / static_cast<double>(ctx.pixels);
    if (n < 4096 || !(without > 0)) continue;
    const KindNoise::Strays a = reference.strays.Of(k), b = light.strays.Of(k);
    std::printf(
        "  %s (%zu pixels): %.4f of the reference's (whose two runs are %+.4f apart); a pixel strays %.4f from frame "
        "to frame for %.4f, 8x8 of them %.4f for %.4f; over 8 frames %.4f for %.4f, %.4f for %.4f\n",
        kNames[k], n, with / without, between / without, b.pixel, a.pixel, b.block, a.block, b.run_pixel, a.run_pixel,
        b.run_block, a.run_block);
    if (std::abs(with / without - 1) > std::abs(verdict.off)) verdict.off = with / without - 1;
    verdict.noisier = std::max(verdict.noisier, b.pixel / a.pixel);
    verdict.blocks = std::max(verdict.blocks, b.block / a.block);
  }
  Apart off, noise;
  for (uint32_t top = 0; top + kTile <= ctx.height; top += kTile)
    for (uint32_t left = 0; left + kTile <= ctx.width; left += kTile) {
      double a = 0, b = 0, c = 0;
      for (uint32_t y = top; y < top + kTile; ++y)
        for (uint32_t x = left; x < left + kTile; ++x) {
          const size_t p = size_t{y} * ctx.width + x;
          a += reference.sum[p];
          b += light.sum[p];
          c += again.sum[p];
        }
      const double mean = (a + c) * 0.5, over = mean + 0.05 * whole * kTile * kTile;
      if (!(mean > 0)) continue;
      off.Add((b - mean) / over);
      noise.Add((c - a) / over);
    }
  // (The mean of the two runs has half the noise of one: three quarters of what they are apart by.)
  verdict.apart = std::sqrt(std::max(0.0, off.Mean(off.squares) - 0.75 * noise.Mean(noise.squares)));
  std::printf(
      "  %zu tiles of %u pixels a side: %.4f apart beside the noise (with it %.4f, the two runs %.4f); past a tenth "
      "%.4f of them (%.4f), past a quarter %.4f (%.4f)\n",
      off.n, kTile, verdict.apart, std::sqrt(off.Mean(off.squares)), std::sqrt(noise.Mean(noise.squares)),
      off.Mean(off.tenth), noise.Mean(noise.tenth), off.Mean(off.quarter), noise.Mean(noise.quarter));
  const double both = light.nearby.Share(), alone = (reference.nearby.Share() + again.nearby.Share()) * 0.5;
  std::printf("  a pixel strays together with those within 4 of it %.4f of the way for %.4f\n", both, alone);
  std::printf("  the brightest pixel %.4g nits for %.4g; the last quarter of the frames %+.4f of the first for %+.4f\n",
              light.most, std::max(reference.most, again.most), light.late / light.early - 1,
              again.late / again.early - 1);
  // Both signs mean dependence. Moving from negative correlation toward zero is an improvement.
  // Keep the signed readings above so a change in sign is visible in the report.
  verdict.nearby = std::abs(both) - std::abs(alone);
  return verdict;
}

void Picture(const Context& ctx, const std::string& name, const std::vector<double>& sum, double over) {
  if (ctx.images.empty()) return;
  std::vector<float> image(ctx.pixels * 3);
  for (size_t p = 0; p < ctx.pixels; ++p)
    std::fill_n(image.begin() + static_cast<std::ptrdiff_t>(p * 3), 3, static_cast<float>(sum[p] / over));
  WritePfm(ctx.images + "_" + name + ".pfm", ctx.width, ctx.height, image);
}

// The build's own way, then the folders' of `folder` by their names. None: one could not be loaded.
std::vector<std::unique_ptr<Way>> Ways(Context& ctx, const std::string& folder) {
  std::vector<std::unique_ptr<Way>> ways;
  ways.push_back(std::make_unique<Way>("build"));
  std::vector<std::filesystem::path> folders;
  for (const auto& entry : std::filesystem::directory_iterator(folder))
    if (entry.is_directory()) folders.push_back(entry.path());
  std::sort(folders.begin(), folders.end());
  for (const auto& path : folders) {
    ways.push_back(std::make_unique<Way>(path.filename().string()));
    if (ways.back()->Load(ctx, path)) continue;
    ctx.check(false, "the variant " + path.string() + " could not be loaded: " + ctx.error);
    return {};
  }
  return ways;
}

}  // namespace

void CheckOwnRays(Context& ctx, size_t slot, const std::vector<uint8_t>& kinds, uint32_t frames) {
  probes::SetBounceCache(true, true);
  uint32_t clock = 64000;
  Way build("the build");
  Light light(ctx, kinds);
  if (!Measure(ctx, slot, build, frames, &clock, &light)) return;
  Picture(ctx, "build", light.sum, frames);

  // Compare against two runs of each control to estimate the reference noise.
  struct Against {
    bool ran = false;
    double cells = 0;  // of what moves, in the other way
    Verdict verdict;
  };
  const auto against = [&](Way own, const char* name, const char* picture) {
    Light reference(ctx, kinds), again(ctx, kinds);
    if (!Measure(ctx, slot, own, frames, &clock, &reference) || !Measure(ctx, slot, own, frames, &clock, &again))
      return Against{};
    Picture(ctx, picture, reference.sum, frames);
    return Against{true, reference.cells, Compare(ctx, kinds, name, light, reference, again)};
  };

  const Against hits = against(Way("each hit's own rays", test::kOwnRays), "the cells of what moves", "own_hits");
  if (!hits.ran) return;
  ctx.check(light.cells > 0 && hits.cells == 0, "the cells of what moves are not used, or where they are off");
  // (Hair 7% and skin 4% brighter in the cabin since the day comes in by its portholes: a cell is as wide as a collar
  // in the sun. Cells a quarter as wide, MOVING_FINER 4, leave 5 and 1% of it and cost 0.2 to 0.6 ms a frame.)
  ctx.check(std::abs(hits.verdict.off) <= 0.08,
            "with the cells of what moves the light is not as bright as by rays of its own");
  ctx.check(std::max(hits.verdict.noisier, hits.verdict.blocks) <= 1.05,
            "with the cells of what moves the light strays more from frame to frame");
  ctx.check(hits.verdict.apart <= 0.06, "with the cells of what moves the light falls elsewhere");

  const Against pixels = against(Way("shared rays", 0, 1), "independent scenery rays", "shared_pixels");
  if (!pixels.ran) return;
  ctx.check(std::abs(pixels.verdict.off) <= 0.04, "independent scenery rays changed brightness");
  ctx.check(pixels.verdict.noisier <= 1.1, "independent scenery rays increased pixel noise");
  ctx.check(pixels.verdict.blocks <= 1.1, "independent scenery rays increased block noise");
  ctx.check(pixels.verdict.nearby <= 0.05, "independent scenery rays increased the magnitude of nearby correlation");
}

void CompareVariants(Context& ctx, size_t slot, const std::vector<uint8_t>& kinds, uint32_t frames) {
  probes::SetBounceCache(true, true);
  auto ways = Ways(ctx, ctx.variants);
  if (ways.empty()) return;
  // The reference: the variant of that name, or the build's own way.
  const auto named = std::find_if(ways.begin(), ways.end(), [](const auto& w) { return w->name == "reference"; });
  Way& own = named != ways.end() ? **named : *ways.front();
  uint32_t clock = 64000;
  Light reference(ctx, kinds), again(ctx, kinds);
  if (!Measure(ctx, slot, own, frames, &clock, &reference) || !Measure(ctx, slot, own, frames, &clock, &again)) return;
  Picture(ctx, own.name, reference.sum, frames);
  for (const auto& way : ways) {
    if (way.get() == &own) continue;
    Light light(ctx, kinds);
    if (!Measure(ctx, slot, *way, frames, &clock, &light)) return;
    const Verdict v = Compare(ctx, kinds, way->name.c_str(), light, reference, again);
    std::printf("Variant %s: brightness %+.4f, noise %.3f times (blocks %.3f), tiles %.4f apart, nearby %+.4f\n",
                way->name.c_str(), v.off, v.noisier, v.blocks, v.apart, v.nearby);
    Picture(ctx, way->name, light.sum, frames);
  }
}

void TimeVariants(Context& ctx) {
  probes::SetBounceCache(true, true);
  auto ways = Ways(ctx, ctx.variants);
  if (ways.empty()) return;
  std::vector<Timings> times(ways.size());
  uint32_t clock = 64000;
  bool ok =
      std::all_of(times.begin(), times.end(), [&](Timings& t) { return t.Init(ctx, {"cache", "base", "detail"}); });
  for (uint32_t f = 0; ok && f < kWarm; ++f) ok = Frame(ctx, clock++);
  // There and back again: a drift of the clocks falls on all alike.
  for (uint32_t w = 0; ok && w < Timings::kWindows; ++w)
    for (size_t i = 0; ok && i < ways.size(); ++i) {
      const size_t v = w % 2 == 0 ? i : ways.size() - 1 - i;
      ways[v]->Take();
      for (uint32_t f = 0; ok && f < kSettle + Timings::kFrames; ++f)
        ok = Frame(ctx, clock++, f < kSettle ? nullptr : &times[v]);
      ways[v]->Leave();
    }
  std::vector<std::vector<Timings::Windows>> all;  // of each way, each step
  for (size_t v = 0; ok && v < ways.size(); ++v) {
    all.push_back(times[v].StepWindows(ctx));
    ok = all.back().size() == 4 &&
         std::all_of(all.back().back().begin(), all.back().back().end(), [](double ms) { return ms > 0; });
  }
  // Each way by its share of what all took in the same window: the card's clocks change from one to the next.
  const auto shared = [&](size_t v, size_t step, double* error) {
    Timings::Windows mean = {}, share = {};
    for (size_t w = 0; w < mean.size(); ++w) {
      for (const auto& way : all) mean[w] += way[step][w] / double(all.size());
      // A skipped step can take zero ticks in every variant. All tied for this window.
      share[w] = mean[w] > 0 ? all[v][step][w] / mean[w] : 1.0;
    }
    const double whole = Timings::Median(mean), at = Timings::Median(share);
    double squares = 0;
    for (const double s : share) squares += (s - at) * (s - at);
    *error = whole * std::sqrt(squares / double(share.size() * (share.size() - 1)));
    return whole * at;
  };
  double first = 0, error = 0;
  for (size_t v = 0; ok && v < ways.size(); ++v) {
    const double cache = shared(v, 0, &error), base = shared(v, 1, &error), detail = shared(v, 2, &error);
    const double total = shared(v, 3, &error);
    if (v == 0) first = total;
    std::printf("Variant %s: cache %.3f base %.3f detail %.3f total %.3f +- %.3f ms (%+.3f)\n", ways[v]->name.c_str(),
                cache, base, detail, total, error, total - first);
  }
  ctx.check(ok, "the variants were not timed: " + ctx.error);
}

}  // namespace ff7rt::probes_test
