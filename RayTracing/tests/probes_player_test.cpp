// Native HDR irradiance from the game's SampleGI through the shipped RT and
// PT kernels. Exercise the exact UAV layout, G-buffer models and history
// buffers on real frames: every surface the game lights gets our light with the
// composite's marker, finite and as bright in a cut's first frames as later on,
// and what is shown is our light with a share of the bake under it (fill_light.hlsli).
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "bake_grid.hpp"
#include "probes_test.hpp"
#include "reflections.hpp"
#include "textures.hpp"

namespace ff7rt::probes_test {
namespace {
struct Colour {
  float r, g, b, marker;
  double Level() const { return Luminance(r, g, b); }
  bool Valid() const { return r >= 0 && g >= 0 && b >= 0 && std::isfinite(r) && std::isfinite(g) && std::isfinite(b); }
};

Colour ReadHalf(const void* at) {
  using ff7rt::test::HalfToFloat;
  uint16_t h[4];
  memcpy(h, at, sizeof(h));
  return {HalfToFloat(h[0]), HalfToFloat(h[1]), HalfToFloat(h[2]), HalfToFloat(h[3])};
}

struct Coverage {
  uint64_t active = 0, skin = 0, changed = 0, alone = 0, invalid = 0, skips = 0, samples = 0;
  double game = 0, traced = 0, skin_game = 0, skin_traced = 0;
  double Level() const { return traced / std::max(game, 1e-8); }
};

void Measure(const Colour& before, const Colour& after, const Colour& reflection, bool skin, Coverage* c) {
  if (reflection.marker != 0) {
    ++c->samples;
    c->invalid += !reflection.Valid() || !std::isfinite(reflection.marker);
  }
  const bool baked = before.marker > 0 && before.marker < 1.5f;
  if (after.marker != 2) {
    c->skips += baked;
    return;
  }
  if (!after.Valid() || !before.Valid()) {
    ++c->invalid;
    return;
  }
  if (!baked) {
    ++c->alone;  // (the game has no bake there: ours alone)
    return;
  }
  ++c->active;
  const double level = before.Level(), light = after.Level();
  // Half-precision storage gives up to one part in 1024 relative rounding
  // on ordinary values and one step of 2^-24 on the smallest ones.
  c->changed += std::abs(light - level) > 0.002 * level + 6e-8;
  c->game += level;
  c->traced += light;
  if (skin) {
    ++c->skin;
    c->skin_game += level;
    c->skin_traced += light;
  }
}

// --player-profile times the same dispatches on the same loaded materials. A captured
// SampleGI restores the native input on every frame. Exclude the first 32 frames,
// read back once after all intervals and report the median of eight 12-frame means.
// This is for comparing kernels. PresentMon in the running game measures frame times.
struct Timings {
  static constexpr uint32_t kWarm = 32, kWindows = 8, kFrames = 12;
  static constexpr uint32_t kCount = kWindows * kFrames, kMarks = 4, kQueries = kCount * kMarks;

  Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap;
  Microsoft::WRL::ComPtr<ID3D12Resource> data;
  uint64_t ticks = 0;
  ID3D12GraphicsCommandList* list = nullptr;
  uint32_t at = 0;

  bool Init(Context& ctx) {
    const D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kQueries, 0};
    data.Attach(ctx.gpu.Uav(kQueries * sizeof(uint64_t)));
    return data && SUCCEEDED(ctx.gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap))) &&
           SUCCEEDED(ctx.gpu.queue()->GetTimestampFrequency(&ticks)) && ticks;
  }

  void Mark() { list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, at++); }
  static void Extra(void* t) { static_cast<Timings*>(t)->Mark(); }

  bool Report(Context& ctx, bool path, bool high) const {
    if (at != kQueries) return false;
    const auto raw = ctx.gpu.ReadArray<uint64_t>(data.Get(), kQueries);
    if (raw.size() < kQueries || !std::is_sorted(raw.begin(), raw.end())) return false;
    std::printf("Player timing %s %s", path ? "PT" : "RT", high ? "Quality" : "Performance");
    const char* names[kMarks] = {"cache", "base", "detail", "total"};
    for (uint32_t i = 0; i < kMarks; ++i) {
      const uint32_t begin = i + 1 == kMarks ? 0 : i, end = i + 1 == kMarks ? i : i + 1;
      double ms[kWindows] = {};
      for (uint32_t f = 0; f < kCount; ++f)
        ms[f / kFrames] += double(raw[f * kMarks + end] - raw[f * kMarks + begin]) * 1000.0 / double(ticks) / kFrames;
      std::sort(ms, ms + kWindows);
      std::printf(" %s %.4f", names[i], (ms[kWindows / 2 - 1] + ms[kWindows / 2]) * .5);
    }
    std::printf(" ms\n");
    return true;
  }
};

// Evaluate noise before reconstruction. Per-pixel variance alone misses
// coherent grain in neighbouring pixels. For independent samples the variance
// of a sum equals the sum of variances, even with a mixture of materials.
// A block ratio of 1 means uncorrelated on average. A larger ratio indicates
// reinforcement. The reference bake and view are constant throughout the run.
struct Noise {
  static constexpr uint32_t kFrames = 32;
  struct Channel {
    std::vector<double> sum;
    double squares = 0;
    void Add(size_t i, double v) {
      sum[i] += v;
      squares += v * v;
    }
    double Variance() const {
      double means = 0;
      for (double x : sum) means += x * x;
      return std::max(0.0, (squares - means / kFrames) / (kFrames - 1));
    }
  } pixels, waves, tiles;

  // In RT, run the shipped AO kernel on the same depth, TLAS and frame. A
  // common seed can correlate the two estimates even when each stream
  // looks like white noise in isolation. The product here is a diagnostic
  // for fully visible material AO, before albedo and the game's AO curve.
  Channel visibility, product;
  double cross = 0;
  test::AoTrace ao;
  Microsoft::WRL::ComPtr<ID3D12Resource> out;
  bool InitAo(Context& ctx) {
    out.Attach(ctx.gpu.Uav(ctx.pixels * 4));
    return out && ao.Initialize(ctx.gpu, &ctx.error);
  }
  std::vector<float> Occlusion(Context& ctx, uint32_t frame, bool high) {
    const auto& in = ctx.in;
    const test::AoTrace::Scene scene = {ctx.scene.heap, ctx.scene.Slot(0), in.tlas,   in.records, in.uv_soup,
                                        in.masks,       in.view,           ctx.width, ctx.height};
    screen::Inputs params;
    params.kind = screen::Kind::kAo;
    params.ao_rays = high ? 2 : 1;
    params.ao_frame = frame;
    params.ao_radius = 90;
    params.ao_white = true;
    memcpy(params.alpha_limits, in.alpha_limits, sizeof(params.alpha_limits));
    ctx.gpu.Run([&](ID3D12GraphicsCommandList* list) { ao.Record(list, scene, params, out->GetGPUVirtualAddress()); });
    return ctx.gpu.ReadArray<float>(out.Get(), ctx.pixels);
  }
  bool ReportAo(bool high) const {
    if (visibility.sum.size() != pixels.sum.size() || visibility.sum.empty()) return false;
    double covariance = cross;
    for (size_t i = 0; i < pixels.sum.size(); ++i) covariance -= visibility.sum[i] * pixels.sum[i] / kFrames;
    covariance /= kFrames - 1;
    const double v = visibility.Variance();
    const double mixed = product.Variance();
    const double corr = covariance / std::sqrt(v * pixels.Variance());
    const double size = static_cast<double>(pixels.sum.size());
    std::printf("Player AO %s: visibility %.6f, correlation with GI %+.5f, product %.6f, covariance %+.7f\n",
                high ? "Quality" : "Performance", std::sqrt(v / size), corr, std::sqrt(mixed / size),
                covariance / size);
    return v > 0 && mixed > 0 && std::isfinite(corr) && std::abs(corr) < 0.05;
  }

  void Add(const std::vector<uint8_t>& game, const std::vector<uint8_t>& output, const std::vector<float>& ao_values,
           size_t pitch, size_t width, size_t height) {
    const size_t blocks = ((width + 15) / 16) * ((height + 15) / 16);
    pixels.sum.resize(width * height);
    if (!ao_values.empty()) {
      visibility.sum.resize(width * height);
      product.sum.resize(width * height);
    }
    waves.sum.resize(blocks * 8);
    tiles.sum.resize(blocks);
    size_t block = 0;
    for (size_t by = 0; by < height; by += 16) {
      for (size_t bx = 0; bx < width; bx += 16, ++block) {
        double subtotal[8] = {}, total = 0;
        for (size_t y = by; y < std::min(by + 16, height); ++y)
          for (size_t x = bx; x < std::min(bx + 16, width); ++x) {
            const size_t offset = (pitch * y + x) * 8;
            const auto light = ReadHalf(output.data() + offset);
            if (light.marker != 2.0f || !light.Valid()) continue;
            const double baked = ReadHalf(game.data() + offset).Level();
            if (!(baked > 1e-6)) continue;
            const double delta = light.Level() / baked - 1.0;
            const size_t i = y * width + x;
            pixels.Add(i, delta);
            if (!ao_values.empty()) {
              const double a = 0.8 * (ao_values[i] - 1.0);
              visibility.Add(i, a);
              product.Add(i, (1.0 + delta) * (1.0 + a) - 1.0);
              cross += delta * a;
            }
            subtotal[2 * ((y - by) / 4) + (x - bx) / 8] += delta;
            total += delta;
          }
        for (size_t w = 0; w < 8; ++w) waves.Add(block * 8 + w, subtotal[w]);
        tiles.Add(block, total);
      }
    }
  }

  bool Report(bool path, bool high) const {
    const double v = pixels.Variance(), w = waves.Variance(), t = tiles.Variance();
    if (!(v > 0) || !std::isfinite(v + w + t)) return false;
    std::printf("Player noise %s %s: pixel %.6f, 8x4 %.6f, 16x16 %.6f of bake, block ratios %.5f %.5f\n",
                path ? "PT" : "RT", high ? "Quality" : "Performance", std::sqrt(v / pixels.sum.size()),
                std::sqrt(w / waves.sum.size()) / 32, std::sqrt(t / tiles.sum.size()) / 256, std::sqrt(w / v),
                std::sqrt(t / v));
    // On the three native static views these ratios stay close to one.
    // A faster sampler with shared radial strata reached 1.28 to 1.98.
    constexpr double kMaxBlockRatio = 1.15;
    return std::max(w, t) <= kMaxBlockRatio * kMaxBlockRatio * v;
  }
};

// What is shown is our light with a share of the bake under it: one frame with none of it, with nothing else and with
// the share of play. The rays are the same in all three, so the third is the mean of the first two by that share, and
// the bake alone is nowhere brighter than the game has it (our rays shade it). A frame before the three claims the
// bounce cache's cells where its rays meet places first seen: they are lit another way in that frame alone.
void CheckShare(Context& ctx, size_t slot, const std::vector<uint8_t>& game, uint32_t frame,
                const std::function<void(ID3D12GraphicsCommandList*, const gi::LightInputs&)>& pass) {
  auto& sample = ctx.scene.sample;
  const float shares[] = {0, 0, 1, bake_grid::kFill};
  std::vector<uint8_t> frames[4];
  for (int i = 0; i < 4; ++i) {
    gi::LightInputs in = ctx.game_in;
    in.frame = frame;
    if (!sample.Run(sample.shader(), nullptr, &ctx.error, [&](ID3D12GraphicsCommandList* list) {
          gi::LevelSettings level;
          level.room_bake = true;
          level.fill = shares[i];
          gi::RecordSky(list, in, level);
          probes::RecordBegin(list);
          pass(list, in);
          probes::RecordEnd(list);
          gi::RecordEnd(list, in);
        })) {
      ctx.check(false, "the share of the bake was not recorded: " + ctx.error);
      return;
    }
    frames[i] = sample.UavTexels(slot);
  }
  const std::vector<uint8_t>* shown = frames + 1;
  size_t lit = 0, brighter = 0, unlike = 0;
  double open = 0, worst = 0;
  for (uint32_t y = 0; y < ctx.height; ++y)
    for (uint32_t x = 0; x < ctx.width; ++x) {
      const size_t at = (size_t{y} * sample.width() + x) * 8;
      const Colour bake = ReadHalf(game.data() + at);
      if (!(bake.marker > 0 && bake.marker < 1.5f) || !(bake.Level() > 1e-5)) continue;
      const Colour ours = ReadHalf(shown[0].data() + at), fill = ReadHalf(shown[1].data() + at),
                   both = ReadHalf(shown[2].data() + at);
      ++lit;
      open += fill.Level() / bake.Level();
      const float b[] = {bake.r, bake.g, bake.b}, o[] = {ours.r, ours.g, ours.b}, f[] = {fill.r, fill.g, fill.b},
                  s[] = {both.r, both.g, both.b};
      bool above = false, off = false;
      for (int c = 0; c < 3; ++c) {
        above = above || f[c] > b[c] * 1.002f + 1e-6f;
        const double mean = o[c] + (f[c] - o[c]) * double(bake_grid::kFill), by = std::abs(s[c] - mean);
        off = off || by > 0.004 * std::max(double(s[c]), mean) + 1e-6;
        if (mean > 1e-4) worst = std::max(worst, by / mean);
      }
      brighter += above;
      unlike += off;
    }
  std::printf(
      "  the bake alone: %.3f of the game's (our rays shade it) over %zu pixels, brighter than it on %zu; a "
      "third of it under ours: unlike their mean on %zu (at most by %.2g of it)\n",
      open / double(std::max<size_t>(lit, 1)), lit, brighter, unlike, worst);
  ctx.check(lit > ctx.pixels / 2 && brighter == 0 && unlike == 0,
            "what is shown is not our light with a share of the bake under it");
}

bool CheckPlayer(Context& ctx, size_t slot, const std::vector<uint8_t>& game, const std::vector<uint8_t>& models,
                 bool path, bool high, bool profile, bool noise) {
  auto& sample = ctx.scene.sample;
  auto& check = ctx.check;
  auto settings = ctx.game_schedule;
  const auto mode = path   ? probes::IndirectMode::kPath
                    : high ? probes::IndirectMode::kRtGlossyQuality
                           : probes::IndirectMode::kRt;
  const size_t pixels = ctx.pixels;
  const auto pitch = size_t{sample.width()};
  const size_t words = 72 + 3 * pixels;  // header, ray list and one packed sample per pixel
  probes::SetBounceCache(true, true);
  Coverage c, first, settled;
  Timings timings;
  Noise grain;
  if (noise && !path && !grain.InitAo(ctx)) {
    check(false, "could not initialize AO for player lighting: " + ctx.error);
    return false;
  }
  if (profile && !timings.Init(ctx)) {
    check(false, "could not allocate player timestamps");
    return false;
  }
  const uint32_t frames = profile ? Timings::kWarm + Timings::kCount : noise ? Timings::kWarm + Noise::kFrames : 40;
  for (uint32_t f = 0; f < frames; ++f) {
    const bool measure = profile && f >= Timings::kWarm;
    if (f == 16 && (path || !high))
      for (uint32_t& period : settings.periods) period *= 2;
    ctx.update(settings, 1, ctx.camera);
    gi::LightInputs lighting = ctx.game_in;
    lighting.frame = 58000 + f;
    bool recorded = false;
    if (!sample.Run(sample.shader(), nullptr, &ctx.error,
                    [&](ID3D12GraphicsCommandList* list) {
                      probes::RecordBegin(list);
                      if (measure) {
                        timings.list = list;
                        timings.Mark();
                      }
                      probes::RecordBounceCache(list, lighting, f == 0);
                      if (measure) timings.Mark();
                      recorded = probes::RecordPathIndirect(
                          list, lighting, high ? 2 : 1, reflections::Buffer()->GetGPUVirtualAddress(), true, true, 0,
                          true, high ? 2 : 1, 0, f, mode, measure ? &Timings::Extra : nullptr, &timings);
                      if (measure) {
                        timings.Mark();
                        if (f + 1 == frames && timings.at == Timings::kQueries)
                          list->ResolveQueryData(timings.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, Timings::kQueries,
                                                 timings.data.Get(), 0);
                      }
                      probes::RecordEnd(list);
                    }) ||
        !recorded) {
      check(false, "player lighting was not recorded: " + ctx.error);
      return false;
    }
    if (f >= 2 && f < frames - (noise ? Noise::kFrames : 8)) continue;
    const auto output = sample.UavTexels(slot);
    const auto glossy = ctx.gpu.ReadArray<uint32_t>(reflections::Buffer(), words);
    if (output.size() != game.size() || glossy.size() < words) {
      check(false, "incomplete player lighting readback");
      return false;
    }
    if (noise && f >= Timings::kWarm) {
      std::vector<float> visibility;
      if (!path) {
        visibility = grain.Occlusion(ctx, lighting.frame, high);
        if (visibility.size() != pixels) {
          check(false, "incomplete AO readback");
          return false;
        }
      }
      grain.Add(game, output, visibility, pitch, ctx.width, ctx.height);
    }
    for (uint32_t y = 0; y < ctx.height; ++y)
      for (uint32_t x = 0; x < ctx.width; ++x) {
        const size_t p = size_t{y} * ctx.width + x;
        const size_t at = (size_t{y} * pitch + x) * 8;
        const uint32_t model = models[p * 4 + 3] & 15;
        for (Coverage* of : {&c, f < 2 ? &first : &settled})
          Measure(ReadHalf(game.data() + at), ReadHalf(output.data() + at),
                  ReadHalf(glossy.data() + 72 + pixels + 2 * p), model == 3 || model == 5, of);
      }
  }
  std::printf(
      "Player %s %s: %llu active, %llu changed, %llu reflected, %llu without a bake, %llu skipped, %llu invalid, "
      "total %.4f of bake (a cut's first two frames %.4f), skin %.4f over %llu samples\n",
      path ? "PT" : "RT", high ? "Quality" : "Performance", c.active, c.changed, c.samples, c.alone, c.skips, c.invalid,
      settled.Level(), first.Level(), c.skin_traced / std::max(c.skin_game, 1e-8), c.skin);
  if (noise && !path) check(grain.ReportAo(high), "invalid AO statistics or correlated AO and GI samples");
  if (noise) check(grain.Report(path, high), "invalid player noise or block reinforcement above 1.15");
  if (profile) check(timings.Report(ctx, path, high), "invalid player timestamps");
  check(c.invalid == 0, "player lighting gave an invalid light or reflection");
  check(profile || noise || std::abs(first.Level() / settled.Level() - 1) < 0.05,
        "a cut's first frames are not as bright as those after");
  check(c.skips == 0, "lost a receiver marked by the native bake");
  check(c.active >= pixels && c.changed >= pixels / 2 && c.samples > 0, "player lighting failed to engage");
  if (profile || noise) return true;
  CheckShare(ctx, slot, game, 58000 + frames, [&](ID3D12GraphicsCommandList* list, const gi::LightInputs& in) {
    probes::RecordPathIndirect(list, in, high ? 2 : 1, reflections::Buffer()->GetGPUVirtualAddress(), true, true, 0,
                               true, high ? 2 : 1, 0, 100, mode);
  });
  return true;
}
}  // namespace

void RunPlayerLighting(Context& ctx, bool profile, bool noise) {
  auto& sample = ctx.scene.sample;
  size_t slot = sample.uav_count();
  for (size_t u = 0; u < sample.uav_count(); ++u)
    if (sample.UavParam(u) == ctx.pu && sample.UavSlot(u) == ctx.su) slot = u;
  if (slot == sample.uav_count() || !sample.Run(sample.shader(), nullptr, &ctx.error)) {
    ctx.check(false, "could not restore native SampleGI: " + ctx.error);
    return;
  }
  const auto game = sample.UavTexels(slot);
  const auto models = test::ReadFile(ctx.argv6);
  if (models.size() < 4 * ctx.pixels || sample.width() < ctx.width ||
      game.size() < size_t{sample.width()} * ctx.height * 8) {
    ctx.check(false, "missing native lighting or shading models");
    return;
  }
  if (!reflections::Initialize(ctx.gpu.device, ctx.width, ctx.height, &ctx.error)) {
    ctx.check(false, "reflection startup failed: " + ctx.error);
    return;
  }
  for (bool path : {false, true})
    for (bool high : {false, true})
      if (!CheckPlayer(ctx, slot, game, models, path, high, profile, noise)) {
        reflections::Shutdown();
        return;
      }
  reflections::Shutdown();
}

}  // namespace ff7rt::probes_test
