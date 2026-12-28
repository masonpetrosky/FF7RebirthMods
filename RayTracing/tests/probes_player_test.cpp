// Native HDR irradiance from the game's SampleGI through the shipped RT and
// PT kernels. Exercise the exact UAV layout, G-buffer models and history
// buffers on real frames: every surface the game lights gets our light with the
// composite's mark, finite and as bright in a cut's first frames as later on,
// and what is shown is our light with a share of the bake by that mark (fill_light.hlsli).
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include "bake_grid.hpp"
#include "fill_mark.h"
#include "group_reference.hpp"
#include "own_rays.hpp"
#include "player_measures.hpp"
#include "probes_test.hpp"
#include "ray_lift.h"
#include "reflections.hpp"
#include "scene_fit.hpp"
#include "textures.hpp"

namespace ff7rt::probes_test {
namespace {
struct Colour {
  float r, g, b, marker;
  double Level() const { return Luminance(r, g, b); }
  bool Ours() const { return marker >= 2; }  // (fill_mark.h)
  // What the mark has the composite add of the artists' light, by its luminance in their bake.
  fill_mark::Mark Theirs() const { return fill_mark::ReadMark(test::FloatToHalf(marker)); }
  bool Valid() const { return r >= 0 && g >= 0 && b >= 0 && std::isfinite(r) && std::isfinite(g) && std::isfinite(b); }
};

Colour ReadHalf(const void* at) {
  using ff7rt::test::HalfToFloat;
  uint16_t h[4];
  memcpy(h, at, sizeof(h));
  return {HalfToFloat(h[0]), HalfToFloat(h[1]), HalfToFloat(h[2]), HalfToFloat(h[3])};
}

// The view's marks before its light, as the add-on records them (addon_passes_env.cpp, MarkPixels).
void MarkPixels(const Context& ctx, ID3D12GraphicsCommandList* list, const gi::LightInputs& in, bool lifts,
                uint32_t frame) {
  scene_fit::MarkInputs marks = {in.depth, in.gbuffer_b, in.view,    ctx.width, ctx.height,
                                 in.tlas,  in.records,   in.uv_soup, in.masks};
  std::copy_n(in.alpha_limits, 3, marks.alpha_limits);
  if (lifts) marks.gbuffer_a = in.gbuffer_a;
  marks.frame = frame;
  scene_fit::RecordMarks(list, marks);
}

// The marks of the view the player's lighting is asked for, once for all of it: which pixels are strands, by the
// game's shading model (with --images a picture of them), and what the pass takes, with the ray lifts and without. What
// each pixel shows (Kind), empty when they could not be made.
std::vector<uint8_t> MarkView(Context& ctx, const std::vector<uint8_t>& models, bool profile) {
  constexpr uint32_t kTimes = 64;
  D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0};
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap;
  Microsoft::WRL::ComPtr<ID3D12Resource> data;
  data.Attach(ctx.gpu.Uav(4 * sizeof(uint64_t)));
  uint64_t ticks = 0;
  if (!data || FAILED(ctx.gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap))) ||
      FAILED(ctx.gpu.queue()->GetTimestampFrequency(&ticks)) || ticks == 0) {
    ctx.check(false, "no timestamps for the view's marks");
    return {};
  }
  auto& sample = ctx.scene.sample;
  if (!sample.Run(sample.shader(), nullptr, &ctx.error, [&](ID3D12GraphicsCommandList* list) {
        for (UINT lifts = 0; lifts < 2; ++lifts) {
          for (uint32_t i = 0; i < 4; ++i) MarkPixels(ctx, list, ctx.game_in, lifts != 0, i);  // (asks_first.hlsli)
          list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * lifts);
          for (uint32_t i = 0; profile && i < kTimes; ++i) MarkPixels(ctx, list, ctx.game_in, lifts != 0, i);
          list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * lifts + 1);
        }
        list->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, data.Get(), 0);
      })) {
    ctx.check(false, "the view's marks were not recorded: " + ctx.error);
    return {};
  }
  if (profile) {
    const auto raw = ctx.gpu.ReadArray<uint64_t>(data.Get(), 4);
    const auto ms = [&](int i) { return double(raw[i + 1] - raw[i]) * 1000.0 / double(ticks) / kTimes; };
    std::printf("Marks timing: strands %.4f ms, with the ray lifts %.4f ms\n", ms(0), ms(2));
  }
  MarkBright(ctx);
  const auto words =
      ctx.gpu.ReadArray<uint32_t>(scene_fit::Buffer(), scene_fit::BufferBytes(ctx.width, ctx.height) / 4);
  const size_t bright_at = FF7RT_BRIGHT_MARKS_AT(ctx.width, ctx.height);
  uint64_t bright_seen[16] = {};
  const uint32_t row = FF7RT_BODY_MARKS_ROW(ctx.width);
  uint64_t marked[16] = {}, seen[16] = {}, others = 0;
  std::vector<uint8_t> kinds(ctx.pixels);
  std::vector<float> image(ctx.images.empty() ? 0 : ctx.pixels * 3, 0.0f);
  for (uint32_t y = 0; y < ctx.height; ++y)
    for (uint32_t x = 0; x < ctx.width; ++x) {
      const size_t p = size_t{y} * ctx.width + x;
      const uint32_t model = models[p * 4 + 3] & 15;
      const bool mark = ((words[FF7RT_BODY_MARKS_AT + size_t{y} * row + x / 32] >> (x % 32)) & 1u) != 0;
      const bool bright = ((words[bright_at + size_t{y} * row + x / 32] >> (x % 32)) & 1u) != 0;
      ++seen[model];
      marked[model] += mark;
      bright_seen[model] += bright;
      kinds[p] = model == 3 || model == 5 ? kSkin
                 : model == 9             ? kEyes
                 : model == 7             ? kHair
                 : mark                   ? kStrands
                 : bright                 ? kBright
                                          : kRest;
      others += mark && (model == 0 || model == 3 || model == 5 || model == 7 || model == 9);
      if (mark && !image.empty()) std::fill_n(image.begin() + static_cast<std::ptrdiff_t>(p * 3), 3, 1.0f);
    }
  if (!image.empty()) WritePfm(ctx.images + "_marks.pfm", ctx.width, ctx.height, image);
  std::printf("Strands marked, by shading model:");
  for (int m = 0; m < 16; ++m)
    if (marked[m] != 0) std::printf(" %d %llu of %llu;", m, marked[m], seen[m]);
  std::printf("\nBright surfaces, by shading model:");
  for (int m = 0; m < 16; ++m)
    if (bright_seen[m] != 0) std::printf(" %d %llu of %llu;", m, bright_seen[m], seen[m]);
  std::printf("\n");
  ctx.check(others == 0, "marks on skin, eyes, hair or unlit things");
  return kinds;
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
  if (!after.Ours()) {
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
  const double level = before.Level(), light = after.Level() + after.Theirs().light;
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
            if (!light.Ours() || !light.Valid()) continue;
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
    // Ray tracing's Performance preset gives two pixels of the scenery one ray (recon.md, "Two pixels, one ray"): if
    // all of a block's stand in pairs, that is the square root of two (Kalm's inn and street 1.36 and 1.32).
    const double most = path || high ? 1.15 : 1.15 * std::sqrt(2.0);
    return std::max(w, t) <= most * most * v;
  }
};

// What is shown is our light with a share of the bake: one frame with none of it, with nothing else and with the share
// of play. The rays are the same in all three, so our light goes down by the share, and the mark over it asks for that
// share of what it asks for where the bake is alone: nowhere more than the game has there (our rays shade it). A frame
// before the three claims the bounce cache's cells where its rays meet places first seen: they are lit another way in
// that frame alone. (A cell that two rays claim at once waits a frame longer: a pixel or two of two million.)
void CheckShare(Context& ctx, size_t slot, const std::vector<uint8_t>& game, uint32_t frame,
                const std::function<void(ID3D12GraphicsCommandList*, const gi::LightInputs&)>& pass) {
  auto& sample = ctx.scene.sample;
  const test::OwnRays own_rays;
  constexpr float kShare = 1 / 3.0f;
  const float shares[] = {0, 0, 1, kShare, ctx.level.fill};  // (the last: as it was, for what comes after)
  std::vector<uint8_t> frames[5];
  for (int i = 0; i < 5; ++i) {
    gi::LightInputs in = ctx.game_in;
    in.frame = frame;
    if (!sample.Run(sample.shader(), nullptr, &ctx.error, [&](ID3D12GraphicsCommandList* list) {
          gi::LevelSettings level = ctx.level;
          level.fill = shares[i];
          level.votes_at_composite = true;  // (which none are cast at here: the sky stays)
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
  size_t lit = 0, brighter = 0, unlike = 0, mistold = 0;
  double open = 0, worst = 0;
  for (uint32_t y = 0; y < ctx.height; ++y)
    for (uint32_t x = 0; x < ctx.width; ++x) {
      const size_t at = (size_t{y} * sample.width() + x) * 8;
      const Colour bake = ReadHalf(game.data() + at);
      if (!(bake.marker > 0 && bake.marker < 1.5f) || !(bake.Level() > 1e-5)) continue;
      const Colour ours = ReadHalf(shown[0].data() + at), fill = ReadHalf(shown[1].data() + at),
                   both = ReadHalf(shown[2].data() + at);
      ++lit;
      // A mark's brightness is one of the two steps it lies between (3% apart: MarkBetween), how large a part it is
      // the nearer one (a quarter of a stop apart).
      const fill_mark::Mark whole = fill.Theirs(), third = both.Theirs();
      open += whole.light / bake.Level();
      brighter += whole.light > bake.Level() * 1.031 + 7e-5;
      const float o[] = {ours.r, ours.g, ours.b}, f[] = {fill.r, fill.g, fill.b}, s[] = {both.r, both.g, both.b};
      bool off = false;
      for (int c = 0; c < 3; ++c) {
        const double by = std::max(std::abs(s[c] - o[c]), std::abs(f[c] - o[c]));
        off = off || by > 0.004 * std::max({s[c], f[c], o[c]}) + 1e-6;
        if (o[c] > 1e-4) worst = std::max(worst, by / o[c]);
      }
      unlike += off;
      const double part = whole.light * kShare;
      mistold +=
          ours.Theirs().light != 0 || !both.Ours() ||
          (part > 1e-3 && whole.part > 0.03 &&
           (std::abs(third.light / part - 1) > 0.04 || std::abs(third.light / third.part / bake.Level() - 1) > 0.125));
    }
  std::printf(
      "  what the rooms lack: %.3f of the game's (our rays shade it) over %zu pixels, more than all of it on %zu; ours "
      "is "
      "another light with it on %zu (at most by %.2g of it), and of a third of it another part asked for on %zu\n",
      open / double(std::max<size_t>(lit, 1)), lit, brighter, unlike, worst, mistold);
  ctx.check(lit > ctx.pixels / 2 && brighter == 0 && unlike <= lit / 500000,
            "the artists' light in a room that lacks it changes ours");
  ctx.check(mistold <= lit / 100000, "the mark does not ask for the artists' share");
}

bool CheckPlayer(Context& ctx, size_t slot, const std::vector<uint8_t>& game, const std::vector<uint8_t>& kinds,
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
  KindNoise strays(kinds, ctx.width, ctx.height);
  std::vector<float> level(noise ? pixels : 0);
  if (noise && !path && !grain.InitAo(ctx)) {
    check(false, "could not initialize AO for player lighting: " + ctx.error);
    return false;
  }
  // (With --player-profile the composite's part too, over a picture without reflections of the game's own.)
  Microsoft::WRL::ComPtr<ID3D12Resource> mirrors;
  auto resolve = reflections::RrForm({});
  resolve.shared_sample = true;
  if (profile)
    mirrors.Attach(test::UploadTexture(ctx.gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, ctx.width, ctx.height, {{}}));
  if (profile && (!mirrors || !timings.Init(ctx, {"cache", "base", "detail", "composite"}))) {
    check(false, "could not allocate player timestamps");
    return false;
  }
  const uint32_t frames = profile ? Timings::kWarm + Timings::kCount : noise ? Timings::kWarm + Noise::kFrames : 40;
  // (With --images what the composite gets, a pixel's mean over the settled frames, for tools/ambient_look.py: our
  // light on it and what it mirrors, in nits, and what is asked for of the artists': how bright that is and how large a
  // part of their bake.)
  const bool pictures = !ctx.images.empty() && !profile && !noise;
  std::vector<float> shown[3];
  uint32_t settled_frames = 0;
  if (pictures)
    for (auto& image : shown) image.assign(pixels * 3, 0.0f);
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
                      if (measure) timings.Begin(list);
                      probes::RecordBounceCache(list, lighting, f == 0);
                      if (measure) timings.Mark();
                      recorded = probes::RecordPathIndirect(
                          list, lighting, high ? 2 : 1, reflections::Buffer()->GetGPUVirtualAddress(), true, true, 0,
                          true, high ? 2 : 1, ctx.pt_test_bits, f, mode, measure ? &Timings::Extra : nullptr, &timings);
                      if (measure) timings.Mark();
                      if (profile) {
                        gi::LightInputs in = lighting;
                        in.b = {};
                        recorded &=
                            reflections::RecordResolve(list, in, resolve, mirrors.Get(),
                                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, &ctx.error);
                      }
                      if (measure) timings.Mark();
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
    const bool picture = pictures && f >= 2;
    settled_frames += picture;
    for (uint32_t y = 0; y < ctx.height; ++y)
      for (uint32_t x = 0; x < ctx.width; ++x) {
        const size_t p = size_t{y} * ctx.width + x;
        const size_t at = (size_t{y} * pitch + x) * 8;
        const Colour light = ReadHalf(output.data() + at), mirrored = ReadHalf(glossy.data() + 72 + pixels + 2 * p);
        for (Coverage* of : {&c, f < 2 ? &first : &settled})
          Measure(ReadHalf(game.data() + at), light, mirrored, kinds[p] == kSkin, of);
        if (noise) level[p] = light.Ours() && light.Valid() ? static_cast<float>(light.Level() / ctx.pre_exposure) : 0;
        if (!picture) continue;
        const Colour* of[2] = {&light, &mirrored};
        for (int i = 0; i < 2; ++i)
          if (of[i]->Valid()) {
            const float scale = i == 0 ? 1.0f / ctx.pre_exposure : 1.0f;
            shown[i][p * 3] += of[i]->r * scale;
            shown[i][p * 3 + 1] += of[i]->g * scale;
            shown[i][p * 3 + 2] += of[i]->b * scale;
          }
        const fill_mark::Mark mark = light.Theirs();
        shown[2][p * 3] += mark.light / ctx.pre_exposure;
        shown[2][p * 3 + 1] += mark.part;
      }
    if (noise && f >= Timings::kWarm) strays.Add(level);
  }
  for (int i = 0; pictures && i < 3; ++i) {
    constexpr const char* kNames[] = {"_light.pfm", "_mirrored.pfm", "_artists.pfm"};
    for (float& v : shown[i]) v /= static_cast<float>(std::max(settled_frames, 1u));
    WritePfm(ctx.images + (path ? "_pt" : "_rt") + (high ? "q" : "") + kNames[i], ctx.width, ctx.height, shown[i]);
  }
  std::printf(
      "Player %s %s: %llu active, %llu changed, %llu reflected, %llu without a bake, %llu skipped, %llu invalid, "
      "total %.4f of bake (a cut's first two frames %.4f), skin %.4f over %llu samples\n",
      path ? "PT" : "RT", high ? "Quality" : "Performance", c.active, c.changed, c.samples, c.alone, c.skips, c.invalid,
      settled.Level(), first.Level(), c.skin_traced / std::max(c.skin_game, 1e-8), c.skin);
  if (noise && !path) check(grain.ReportAo(high), "invalid AO statistics or correlated AO and GI samples");
  if (noise)
    strays.Report(path   ? high ? "bounced, PT Quality, nits" : "bounced, PT Performance, nits"
                  : high ? "bounced, RT Quality, nits"
                         : "bounced, RT Performance, nits");
  if (noise) check(grain.Report(path, high), "invalid player noise, or a block's pixels stray together");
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

// Path tracing's light on the view's scenery, each pixel's mean over frames: the light of `frames` frames after `warm`
// that only fill the bounce cache, with the rays starting over our copy of the surface (`lifts`, ray_lift.hlsl) or not.
struct Settled {
  std::vector<float> light;    // nits, a pixel; -1 where none is ours
  std::vector<uint8_t> lifts;  // a byte a pixel, rows of whole words
};

bool Settle(Context& ctx, size_t slot, bool lifts, uint32_t warm, uint32_t frames, uint32_t* frame, Settled* out) {
  auto& sample = ctx.scene.sample;
  out->light.assign(ctx.pixels, 0.0f);
  std::vector<uint32_t> n(ctx.pixels);
  for (uint32_t f = 0; f < warm + frames; ++f, ++*frame) {
    ctx.update(ctx.game_schedule, 1, ctx.camera);
    gi::LightInputs in = ctx.game_in;
    in.frame = *frame;
    if (!sample.Run(sample.shader(), nullptr, &ctx.error, [&](ID3D12GraphicsCommandList* list) {
          MarkPixels(ctx, list, in, lifts, in.frame);
          probes::RecordBegin(list);
          probes::RecordBounceCache(list, in, false);
          probes::RecordPathIndirect(list, in, 1, reflections::Buffer()->GetGPUVirtualAddress(), true, true, 0, true, 1,
                                     0, 100, probes::IndirectMode::kPath);
          probes::RecordEnd(list);
        })) {
      ctx.check(false, "the light of the stale scene was not recorded: " + ctx.error);
      return false;
    }
    if (f < warm) continue;
    const std::vector<uint8_t> output = sample.UavTexels(slot);
    for (uint32_t y = 0; y < ctx.height; ++y)
      for (uint32_t x = 0; x < ctx.width; ++x) {
        const Colour c = ReadHalf(output.data() + (size_t{y} * sample.width() + x) * 8);
        if (!c.Ours() || !c.Valid()) continue;
        const size_t p = size_t{y} * ctx.width + x;
        out->light[p] += static_cast<float>(c.Level());
        ++n[p];
      }
  }
  for (size_t p = 0; p < ctx.pixels; ++p) out->light[p] = n[p] != 0 ? out->light[p] / static_cast<float>(n[p]) : -1;
  const size_t row = FF7RT_RAY_LIFTS_ROW(ctx.width) * size_t{4};
  out->lifts =
      ctx.gpu.Read(scene_fit::Buffer(), row * ctx.height, uint64_t{FF7RT_RAY_LIFTS_AT(ctx.width, ctx.height)} * 4);
  return true;
}
}  // namespace

// The same view while the game streams (docs/recon.md, "Our copy before the drawn surface"): every mesh of our scene
// that has a coarser detail left takes the one `coarser` steps on, as before a copy has followed the game's; the depth
// and the G-buffers stay the frame's. The light then against that with the right scene, with the lifts and without.
void RunStaleLighting(Context& ctx, uint32_t coarser) {
  auto& sample = ctx.scene.sample;
  test::KalmScene& kalm = ctx.scene.kalm;
  size_t slot = sample.uav_count();
  for (size_t u = 0; u < sample.uav_count(); ++u)
    if (sample.UavParam(u) == ctx.pu && sample.UavSlot(u) == ctx.su) slot = u;
  if (slot == sample.uav_count() || !reflections::Initialize(ctx.gpu.device, ctx.width, ctx.height, &ctx.error)) {
    ctx.check(false, "the stale scene's light has no output: " + ctx.error);
    return;
  }
  const uint32_t frames = 64;
  uint32_t frame = 70000;
  Settled right, lifted, plain;
  probes::SetBounceCache(true, true);
  bool ok = Settle(ctx, slot, true, 60, frames, &frame, &right);
  // Every mesh's mip, `coarser` steps on.
  size_t meshes = 0, changed = 0;
  std::vector<test::FakeGame*> games = {&kalm.game};
  for (const auto& g : kalm.more_games) games.push_back(g.get());
  std::map<uint64_t, uint32_t> serials;
  const auto serial = [&](uint64_t fingerprint) {
    capture::Manager::GroupView view;
    return kalm.manager.GroupOf(fingerprint, &view) ? view.serial : 0u;
  };
  constexpr auto kCulling = PassKind::kCulling;
  for (test::FakeGame* g : games)
    for (const auto& [element, x] : g->expected[static_cast<int>(kCulling)].elements) {
      auto mips = test::As<uint32_t>(test::GroupArray(*g, kCulling, 3, element));
      const std::vector<uint8_t> infos = test::GroupArray(*g, kCulling, 2, element);
      size_t here = 0;
      for (size_t m = 0; m < mips.size() && (m + 1) * 112 <= infos.size(); ++m) {
        const int64_t last = int64_t{test::LoadAt<int32_t>(infos, m * 112 + 20)} - 1;
        const int64_t to = std::min<int64_t>(int64_t{mips[m]} + coarser, last);
        if (to <= int64_t{mips[m]}) continue;
        mips[m] = static_cast<uint32_t>(to);
        ++here;
      }
      meshes += mips.size();
      changed += here;
      if (here == 0) continue;
      if (const uint32_t before = serial(x.fingerprint); before != 0) serials.emplace(x.fingerprint, before);
      ctx.check(g->WriteWords(kCulling, FirstArrayResource(kCulling) + 3, element, mips),
                "the fake game's mips could not be written");
    }
  const auto rebuilt = [&] {
    return std::count_if(serials.begin(), serials.end(), [&](const auto& s) { return serial(s.first) != s.second; });
  };
  for (int i = 0; i < 600 && static_cast<size_t>(rebuilt()) < serials.size(); ++i) kalm.frames().Run();
  kalm.CheckWithDraws(8, true);
  for (gi::LightInputs* in : {&ctx.in, &ctx.game_in}) {
    in->tlas = kalm.manager.tlas()->GetGPUVirtualAddress();
    in->environment_instances = kalm.frames().checks.back().instances;
    kalm.manager.AlphaLimits(in->alpha_limits);
  }
  ok = ok && Settle(ctx, slot, true, 60, frames, &frame, &lifted) &&
       Settle(ctx, slot, false, 60, frames, &frame, &plain);
  reflections::Shutdown();
  if (!ok) return;
  // Pixels lit by the right scene that the stale one leaves in the dark.
  size_t lit = 0, dark[2] = {}, half[2] = {}, raised = 0;
  std::vector<float> all;
  for (float v : right.light)
    if (v > 0) all.push_back(v);
  std::nth_element(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(all.size() / 20), all.end());
  const float least = all.empty() ? 0 : all[all.size() / 20];
  const size_t row = FF7RT_RAY_LIFTS_ROW(ctx.width) * size_t{4};
  std::vector<float> images[5];
  for (auto& image : images) image.assign(ctx.pixels * 3, 0.0f);
  for (uint32_t y = 0; y < ctx.height; ++y)
    for (uint32_t x = 0; x < ctx.width; ++x) {
      const size_t p = size_t{y} * ctx.width + x;
      const uint8_t was = right.lifts[y * row + x], is = lifted.lifts[y * row + x];
      raised += is != 0;
      const float values[5] = {right.light[p], lifted.light[p], plain.light[p], static_cast<float>(was),
                               static_cast<float>(is)};
      for (int i = 0; i < 5; ++i) std::fill_n(images[i].begin() + static_cast<std::ptrdiff_t>(p * 3), 3, values[i]);
      if (!(right.light[p] > least)) continue;
      ++lit;
      const Settled* of[2] = {&lifted, &plain};
      for (int i = 0; i < 2; ++i) {
        dark[i] += of[i]->light[p] < 0.1f * right.light[p];
        half[i] += of[i]->light[p] < 0.5f * right.light[p];
      }
    }
  const char* names[5] = {"right", "lifted", "plain", "lifts_right", "lifts_stale"};
  if (!ctx.images.empty())
    for (int i = 0; i < 5; ++i) WritePfm(ctx.images + "_stale_" + names[i] + ".pfm", ctx.width, ctx.height, images[i]);
  const auto percent = [&](size_t v) {
    return 100.0 * static_cast<double>(v) / static_cast<double>(std::max<size_t>(lit, 1));
  };
  std::printf(
      "Our scene %u mip%s behind (%zu of %zu meshes, %lld of %zu groups built again): of %zu lit pixels %.3f%% are "
      "under "
      "a tenth of their light and %.3f%% under half of it, without the lifts %.3f%% and %.3f%%; the rays of %.1f%% of "
      "the view start over ours\n",
      coarser, coarser == 1 ? "" : "s", changed, meshes, static_cast<long long>(rebuilt()), serials.size(), lit,
      percent(dark[0]), percent(half[0]), percent(dark[1]), percent(half[1]),
      100.0 * static_cast<double>(raised) / static_cast<double>(ctx.pixels));
  ctx.check(static_cast<size_t>(rebuilt()) == serials.size() && !serials.empty(), "the scene did not become stale");
  ctx.check(lit > ctx.pixels / 4, "too few lit pixels to judge");
  ctx.check(dark[0] * 4 <= dark[1], "the lifts leave too much of the stale scene's view in the dark");
}

// A settled frame's update of the probes, over the turns of every cascade's: their rays, what the probes keep of them,
// and what the cells between the probes do.
static bool TimeUpdates(Context& ctx) {
  Timings timings;
  if (!timings.Init(ctx, {"rays", "blend", "rooms"})) return false;
  ctx.update(ctx.game_schedule, Timings::kWarm, ctx.camera);
  for (uint32_t f = 0; f < Timings::kCount; ++f)
    ctx.gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &ctx.scene.heap);
      probes::RecordBegin(list);
      timings.Begin(list);
      probes::RecordTrace(list, ctx.in, ctx.camera, ctx.frame++, ctx.game_schedule, ctx.lamp_address, ctx.lamp_count);
      timings.Mark();
      probes::RecordBlend(list, ctx.in, &Timings::Extra, &timings);
      timings.Mark();
      probes::RecordEnd(list);
    });
  ctx.update(ctx.game_schedule, 8, ctx.camera);  // (what glows is back in the constants that the next passes read)
  return timings.Report(ctx, "the probes' update");
}

void RunPlayerLighting(Context& ctx, bool profile, bool noise, uint32_t own_rays) {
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
  const std::vector<uint8_t> kinds = MarkView(ctx, models, profile);
  if (kinds.empty()) return;
  if (!ctx.images.empty() && !profile) {  // (the bake's grid, for tools that take its rules apart)
    const std::vector<uint8_t> grid = ctx.gpu.Read(gi::LevelBuffer(), bake_grid::kGridEnd);
    std::ofstream(ctx.images + "_grid.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(grid.data()), static_cast<std::streamsize>(grid.size()));
  }
  if (own_rays != 0 || !ctx.variants.empty()) {
    if (ctx.variants.empty()) CheckOwnRays(ctx, slot, kinds, own_rays);
    else if (profile) TimeVariants(ctx);
    else CompareVariants(ctx, slot, kinds, own_rays != 0 ? own_rays : 64);
    reflections::Shutdown();
    return;
  }
  for (uint32_t t = 0; profile && t < std::max(ctx.update_times, 1u); ++t)
    ctx.check(TimeUpdates(ctx), "invalid timestamps of the probes' update");
  if (ctx.update_times != 0) {
    reflections::Shutdown();
    return;
  }
  RunPlayerDirect(ctx, kinds, profile, noise);
  for (bool path : {false, true})
    for (bool high : {false, true})
      if (!CheckPlayer(ctx, slot, game, kinds, path, high, profile, noise)) {
        reflections::Shutdown();
        return;
      }
  reflections::Shutdown();
}

}  // namespace ff7rt::probes_test
