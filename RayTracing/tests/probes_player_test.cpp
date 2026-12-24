// Native HDR irradiance from the game's SampleGI through the shipped RT and
// PT kernels. Exercise the exact UAV layout, G-buffer models and history
// buffers while checking the tone and exposure limits independently on CPU.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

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
  uint64_t active = 0, skin = 0, changed = 0, black = 0, outside = 0, invalid = 0, skips = 0, samples = 0;
  double game = 0, traced = 0, skin_game = 0, skin_traced = 0;
};

void Measure(const Colour& before, const Colour& after, const Colour& reflection, bool skin, bool path, Coverage* c) {
  if (reflection.marker != 0) {
    ++c->samples;
    c->invalid += !reflection.Valid() || !std::isfinite(reflection.marker);
  }
  if (after.marker != 3) {
    c->skips += before.marker > 0 && before.marker < 1.5f;
    return;
  }
  ++c->active;
  if (!after.Valid() || !before.Valid() || !(before.marker > 0 && before.marker < 1.5f)) {
    ++c->invalid;
    return;
  }
  const double level = before.Level(), light = after.Level();
  const double scale = (path ? 0.60 : 0.44) * (skin ? 0.40 : 1.0);
  // Half-precision storage gives up to one part in 1024 relative rounding
  // on ordinary values and one step of 2^-24 on the smallest ones.
  const double epsilon = 0.002 * level + 6e-8;
  c->outside += light < level * (1 - scale / 2.4) - epsilon || light > level * (1 + scale / 0.8) + epsilon;
  if (level == 0) {
    ++c->black;
    c->invalid += light != 0;
  }
  c->changed += std::abs(light - level) > epsilon;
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
  static constexpr uint32_t kCount = kWindows * kFrames, kMarks = 5, kQueries = kCount * kMarks;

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
    const char* names[kMarks] = {"cache", "base", "detail", "floor", "total"};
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
            if (light.marker != 3.0f || !light.Valid()) continue;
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

bool CheckPlayer(Context& ctx, size_t slot, const std::vector<uint8_t>& game, const std::vector<uint8_t>& models,
                 bool path, bool high, bool profile, bool noise) {
  auto& sample = ctx.scene.sample;
  auto& check = ctx.check;
  auto settings = ctx.game_schedule;
  settings.bake_guided = true;
  const auto mode = path   ? probes::IndirectMode::kPath
                    : high ? probes::IndirectMode::kRtGlossyQuality
                           : probes::IndirectMode::kRt;
  const size_t pixels = ctx.pixels;
  const auto pitch = size_t{sample.width()};
  const size_t words = 72 + 3 * pixels;  // header, ray list and one packed sample per pixel
  probes::SetBounceCache(true, true);
  Coverage c;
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
                          list, lighting, high ? 2 : 1, reflections::Buffer()->GetGPUVirtualAddress(), true, true, true,
                          0, true, high ? 2 : 1, 0, f, mode, measure ? &Timings::Extra : nullptr, &timings);
                      if (measure) timings.Mark();
                      if (recorded) probes::RecordFloor(list, lighting, f == 0);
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
        Measure(ReadHalf(game.data() + at), ReadHalf(output.data() + at), ReadHalf(glossy.data() + 72 + pixels + 2 * p),
                model == 3 || model == 5, path, &c);
      }
  }
  std::printf(
      "Player %s %s: %llu active, %llu changed, %llu reflected, %llu black, %llu skipped, "
      "%llu invalid, %llu out of bounds, total %.4f of bake, skin %.4f over %llu samples\n",
      path ? "PT" : "RT", high ? "Quality" : "Performance", c.active, c.changed, c.samples, c.black, c.skips, c.invalid,
      c.outside, c.traced / std::max(c.game, 1e-8), c.skin_traced / std::max(c.skin_game, 1e-8), c.skin);
  if (noise && !path) check(grain.ReportAo(high), "invalid AO statistics or correlated AO and GI samples");
  if (noise) check(grain.Report(path, high), "invalid player noise or block reinforcement above 1.15");
  if (profile) check(timings.Report(ctx, path, high), "invalid player timestamps");
  check(c.invalid == 0 && c.outside == 0, "player lighting violated the bake or reflection limits");
  check(c.skips == 0, "lost a receiver marked by the native bake");
  check(c.active >= pixels && c.changed >= pixels / 2 && c.samples > 0, "player lighting failed to engage");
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
