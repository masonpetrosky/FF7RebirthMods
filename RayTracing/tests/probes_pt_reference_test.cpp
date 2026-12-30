// Split module of probes_test.cpp: --pt-reference <frames> (docs/plan.md, stage 7 item 5): the path-traced mode's
// indirect light (src/indirect/path_indirect.hlsl, recorded as the add-on records it) against the tests' references,
// and the game's specular factor at the reference's pixels. SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "gpu/compute.hpp"
#include "indirect/probes.hpp"
#include "kGiFactor.h"
#include "probes_test.hpp"
#include "textures.hpp"
#include "water/reflections.hpp"

namespace ff7rt::probes_test {

std::vector<float> GameFactor(Context& ctx) {
  auto& gpu = ctx.gpu;
  const size_t ref_pixels = size_t{ctx.ref_w} * ctx.ref_h;
  ID3D12PipelineState* factor_pso = ctx.pso(kGiFactor, sizeof(kGiFactor), "the game's specular factor");
  ID3D12Resource* c_buffer =
      ctx.gbuffer_c.size() >= ctx.pixels * 4 ? gpu.Default(ctx.gbuffer_c.data(), ctx.pixels * 4) : nullptr;
  ctx.check(factor_pso != nullptr && c_buffer != nullptr, "the game's specular factor: no pipeline or no G-buffer C");
  std::vector<float> factor;
  if (factor_pso != nullptr && c_buffer != nullptr) {
    ctx.gbuffer_c_address = c_buffer->GetGPUVirtualAddress();
    ID3D12Resource* f = gpu.Uav(ref_pixels * 16);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ctx.bind_test(list, factor_pso, f, ctx.in, kStep, ctx.ref_w, 0, nullptr);
      list->Dispatch((ctx.ref_w + 7) / 8, (ctx.ref_h + 7) / 8, 1);
    });
    factor = gpu.ReadArray<float>(f, ref_pixels * 4);
    f->Release();
    ctx.gbuffer_c_address = 0;
  }
  if (factor_pso != nullptr) factor_pso->Release();
  if (c_buffer != nullptr) c_buffer->Release();
  return factor;
}

namespace {

// A pixel's surface as PathIndirectBase sorts it (src/indirect/path_indirect.hlsl), from G-buffer B's bytes (B8G8R8A8:
// the roughness its blue, the metallic its red, the shading model its alpha's low four bits; game_surface.hlsli). The
// characters' and props' pixels by the camera ray's hit (Facing), where the pass asks DynamicSurfaceKind: the two
// differ on a few edge pixels.
struct Surface {
  bool lit = false;        // takes a specular sample: not hair, not the unlit model
  bool character = false;  // PathIndirectChar's diffuse light
  bool metal = false;      // no diffuse light
  bool own_rays = false;   // PathIndirectSpec's GGX rays; else, lit, the diffuse ray reused
  float roughness = 1, metallic = 0;
};

Surface SurfaceAt(const std::vector<uint8_t>& gbuffer_b, const std::vector<float>& facing, size_t p) {
  Surface s;
  const uint32_t model = gbuffer_b[p * 4 + 3] & 15u;
  const float blue = gbuffer_b[p * 4] / 255.0f, red = gbuffer_b[p * 4 + 2] / 255.0f;
  const bool skin = model == 3 || model == 5 || model == 2;
  s.metallic = model == 9 ? 0.0f : red;
  s.roughness = std::max(0.04f, model == 3 ? blue * 0.93655f : model == 7 ? 0.48f : blue);
  s.lit = model != 7 && model != 0;
  s.character =
      model == 7 || model == 9 || model == 3 || model == 5 || (p * 3 + 1 < facing.size() && facing[p * 3 + 1] > 1.5f);
  s.metal = s.lit && !skin && s.metallic >= 0.99f;
  s.own_rays = s.lit && !skin && (s.metallic >= 0.10f || s.roughness < 0.45f);
  return s;
}

// Ours over the reference in the 64 px tiles of a class of pixels.
// What a frame's noise is measured from, a reference pixel: the sums over the frames of the light's luminance and of
// its square, for the diffuse light (B), the specular light as the composite shows it (R times the game's factor) and
// the two as the composite adds them (the base colour times B, plus that); `frames` the frames with our mark in B.
struct Noise {
  std::vector<double> sums;  // 6 a pixel: diffuse, its square, specular, its square, both, its square
  std::vector<uint32_t> frames;
  std::vector<double> most;  // a pixel's brightest frame of the diffuse light (stage 7 item 6's sparkles)
};

struct ClassTiles {
  std::vector<double> off;  // a tile's ratio minus 1
  double ours = 0, reference = 0;
  size_t pixels = 0;
};

}  // namespace

void RunProbesPtReference(Context& ctx) {
  auto& scene = ctx.scene;
  auto& sample = scene.sample;
  auto& gpu = ctx.gpu;
  auto& check = ctx.check;
  const uint32_t width = ctx.width, ref_w = ctx.ref_w, ref_h = ctx.ref_h;
  const size_t pixels = ctx.pixels, ref_pixels = size_t{ref_w} * ref_h;
  const uint32_t frames = ctx.pt_reference;
  const float pre_exposure = ctx.pre_exposure;
  constexpr uint32_t kWarm = 64;             // frames before those counted: the bounce cache warm
  constexpr uint32_t kTileRef = 64 / kStep;  // reference pixels a 64 px tile's side
  const uint32_t tiles_x = (ref_w + kTileRef - 1) / kTileRef, tiles_y = (ref_h + kTileRef - 1) / kTileRef;

  const std::vector<uint8_t> gbuffer_b = ff7rt::test::ReadFile(ctx.argv6);
  size_t b_uav = sample.uav_count();  // SampleGI's B, which PathIndirect writes through its descriptor
  for (size_t u = 0; u < sample.uav_count(); ++u)
    if (sample.UavParam(u) == ctx.pu && sample.UavSlot(u) == ctx.su) b_uav = u;
  if (ctx.ref.size() < ref_pixels * 4 || gbuffer_b.size() < pixels * 4 || b_uav == sample.uav_count()) {
    check(false, "--pt-reference: no reference, no G-buffer B, or no B among SampleGI's outputs");
    return;
  }
  std::string reflect_error;
  if (!ff7rt::reflections::Initialize(gpu.device, width, ctx.height, &reflect_error)) {
    check(false, "--pt-reference: our reflections' passes not made: " + reflect_error);
    return;
  }
  const auto ref_pixel = [&](size_t r) {
    return (r / ref_w * kStep + kStep / 2) * width + r % ref_w * kStep + kStep / 2;
  };
  std::vector<Surface> surfaces(ref_pixels);
  for (size_t r = 0; r < ref_pixels; ++r) surfaces[r] = SurfaceAt(gbuffer_b, ctx.facing, ref_pixel(r));

  const size_t b_pitch = sample.width();  // B's texels a row (SampleGI's outputs are one size)
  // The game's specular factor and its diffuse colour (G-buffer C's base colour, sRGB bytes, less the metal's share)
  // at the reference's pixels.
  const std::vector<float> factor = GameFactor(ctx);
  if (factor.size() < ref_pixels * 4 || ctx.gbuffer_c.size() < pixels * 4) {
    check(false, "--pt-reference: no specular factor or no G-buffer C");
    ff7rt::reflections::Shutdown();
    return;
  }
  std::vector<float> albedo(ref_pixels * 3);
  for (size_t r = 0; r < ref_pixels; ++r)
    for (int c = 0; c < 3; ++c)
      albedo[r * 3 + c] = std::pow(ctx.gbuffer_c[ref_pixel(r) * 4 + 2 - c] / 255.0f, 2.2f) * (1 - surfaces[r].metallic);
  // PathIndirect over kWarm + `frames` frames, each its own random numbers, the frames after the warming read as Ray
  // Reconstruction gets them: B where our mark is (alpha 2 or more) at the reference's pixels, summed into `diffuse`
  // (rgb un-pre-exposed, .w the frames; a view's array, as fitting_report reads one), and with `specular` each frame's
  // specular sample through the resolve's tests' form (R and 1 added a pixel a frame that has a sample).
  // `installed`: as the add-on records it (the characters and props in a ray's first hop, the sky left to
  // the composite); else as the references see the scene (none of those; what glows at a hit off in both).
  const auto run = [&](bool installed, uint32_t first, std::vector<float>* diffuse, std::vector<float>* specular,
                       Noise* noise) {
    diffuse->assign(pixels * 4, 0.0f);
    if (noise != nullptr) {
      noise->sums.assign(ref_pixels * 6, 0.0);
      noise->frames.assign(ref_pixels, 0);
      noise->most.assign(ref_pixels, 0.0);
    }
    ff7rt::probes::SetBounceCache(true, true);
    if (specular != nullptr)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(ctx.screen_out, 0, ctx.zeros, 0, pixels * 16);
        ff7rt::compute::Transition(list, ctx.screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      });
    ff7rt::reflections::Settings resolve = ff7rt::reflections::RrForm(ff7rt::reflections::Settings{});
    resolve.sky_to_composite = installed;
    for (uint32_t f = 0; f < kWarm + frames; ++f) {
      ff7rt::gi::LightInputs pixel_in = ctx.game_in;
      pixel_in.frame = (first + f) & 0xFFFFu;
      if (!sample.Run(sample.shader(), nullptr, &ctx.error, [&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            ff7rt::probes::RecordBounceCache(list, pixel_in, f == 0);
            ff7rt::probes::RecordPathIndirect(list, pixel_in, 1, ff7rt::reflections::Buffer()->GetGPUVirtualAddress(),
                                              installed, false, 0, installed, 2, ctx.pt_test_bits, 255);
            ff7rt::probes::RecordEnd(list);
          })) {
        check(false, "--pt-reference: SampleGI and PathIndirect: " + ctx.error);
        return false;
      }
      if (f < kWarm) continue;
      if (specular != nullptr)
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ff7rt::gi::LightInputs li = ctx.in;
          li.frame = pixel_in.frame;
          li.b = {};  // the resolve writes no B
          li.out_pitch = width;
          ff7rt::probes::RecordBegin(list);
          list->SetDescriptorHeaps(1, &scene.heap);
          ff7rt::reflections::RecordResolveTests(list, li, resolve, ctx.screen_out->GetGPUVirtualAddress());
          ff7rt::probes::RecordEnd(list);
        });
      const std::vector<uint8_t> b = sample.UavTexels(b_uav);
      // The frame's specular samples as the passes left them (reflections.hlsl, FrameAt: 8 bytes a pixel after the
      // header and the pixels' first 4 bytes each; R as 16-bit floats, then the sample's weight).
      std::vector<uint32_t> words;
      if (noise != nullptr) words = gpu.ReadArray<uint32_t>(ff7rt::reflections::Buffer(), 72 + pixels * 3);
      for (size_t r = 0; r < ref_pixels; ++r) {
        const size_t p = ref_pixel(r), q = (p / width * b_pitch + p % width) * 8;
        if (q + 8 > b.size()) continue;
        uint16_t h[4];
        memcpy(h, b.data() + q, 8);
        if (ff7rt::test::HalfToFloat(h[3]) < 2) continue;  // the game's own (the sky; a frame ours did not run)
        float* v = diffuse->data() + p * 4;
        float light[3];
        for (int c = 0; c < 3; ++c) v[c] += light[c] = ff7rt::test::HalfToFloat(h[c]) / pre_exposure;
        v[3] += 1;
        if (noise == nullptr) continue;
        const uint32_t s0 = words[72 + pixels + p * 2], s1 = words[72 + pixels + p * 2 + 1];
        const bool sampled = ff7rt::test::HalfToFloat(static_cast<uint16_t>(s1 >> 16)) != 0.0f;
        const uint16_t halves[3] = {static_cast<uint16_t>(s0), static_cast<uint16_t>(s0 >> 16),
                                    static_cast<uint16_t>(s1)};
        float shown[3], both[3];
        for (int c = 0; c < 3; ++c) {
          shown[c] = sampled ? ff7rt::test::HalfToFloat(halves[c]) * factor[r * 4 + c] : 0.0f;
          both[c] = albedo[r * 3 + c] * light[c] + shown[c];
        }
        const double lums[3] = {Luminance(light[0], light[1], light[2]), Luminance(shown[0], shown[1], shown[2]),
                                Luminance(both[0], both[1], both[2])};
        for (int k = 0; k < 3; ++k) {
          noise->sums[r * 6 + k * 2] += lums[k];
          noise->sums[r * 6 + k * 2 + 1] += lums[k] * lums[k];
        }
        noise->most[r] = std::max(noise->most[r], lums[0]);
        ++noise->frames[r];
      }
    }
    if (specular != nullptr) *specular = gpu.ReadArray<float>(ctx.screen_out, pixels * 4);
    return true;
  };

  // Ours over the reference per 64 px tile on the reference's pixels of a class that the tests' scene holds: a tile
  // counts with `least` such pixels and light (a thousandth of the brightest tile's mean); with `picture` (a pixel a
  // tile, 0 none) its ratio written there.
  const auto class_tiles = [&](const std::function<bool(size_t)>& in_class, const std::function<double(size_t)>& ours,
                               const std::function<double(size_t)>& reference, uint32_t least,
                               std::vector<float>* picture) {
    std::vector<double> o(size_t{tiles_x} * tiles_y, 0.0), e(o.size(), 0.0);
    std::vector<uint32_t> n(o.size(), 0);
    ClassTiles out;
    for (size_t r = 0; r < ref_pixels; ++r) {
      if (!ctx.fits[ref_pixel(r)] || !in_class(r)) continue;
      const size_t t = (r / ref_w / kTileRef) * tiles_x + r % ref_w / kTileRef;
      const double mine = ours(r), theirs = reference(r);
      o[t] += mine;
      e[t] += theirs;
      ++n[t];
      out.ours += mine;
      out.reference += theirs;
      ++out.pixels;
    }
    double brightest = 0;
    for (size_t t = 0; t < o.size(); ++t)
      if (n[t] >= least) brightest = std::max(brightest, e[t] / n[t]);
    for (size_t t = 0; t < o.size(); ++t)
      if (n[t] >= least && e[t] / n[t] > brightest * 1e-3) {
        out.off.push_back(o[t] / e[t] - 1);
        if (picture != nullptr)
          for (int c = 0; c < 3; ++c) (*picture)[t * 3 + c] = static_cast<float>(o[t] / e[t]);
      }
    return out;
  };
  const auto end = [&]() { ff7rt::reflections::Shutdown(); };
  // A lamp-lit scene's guard (--diffuse-only, tools/run_tests.sh's pt_lamps): the environment's diffuse light alone, by
  // the marks given. Session 114: the deck's drifted 5% over the reference unseen, Kalm's (the sun's) as before.
  const bool diffuse_only = ctx.diffuse_median > 0 && ctx.diffuse_tails > 0;

  // Checks 1 to 4: as the references see the scene.
  std::vector<float> diffuse, specular;
  Noise noise;
  const uint32_t first = 41000u + ctx.pt_seed;
  if (!run(false, first, &diffuse, diffuse_only ? nullptr : &specular, &noise)) return end();
  // A view's array of `from` (ours) on the pixels of the class.
  const auto of_class = [&](bool character, const std::vector<float>& from) {
    std::vector<float> values = from;
    for (size_t r = 0; r < ref_pixels; ++r)
      if (surfaces[r].character != character || surfaces[r].metal) values[ref_pixel(r) * 4 + 3] = 0;
    return values;
  };
  std::printf(
      "the path-traced mode against the references (stage 7 item 5), %u frames after %u warming, as the "
      "references see the scene (the environment alone, no glow, our sky)%s:\n",
      frames, kWarm, ctx.pt_test_bits != 0 ? ", with --pt-test-bits" : "");
  const Fitting env = ctx.fitting_report("the environment's diffuse light (no character, no metal)",
                                         of_class(false, diffuse), false, nullptr, "pt_diffuse");
  if (diffuse_only) {
    char what[200];
    std::snprintf(what, sizeof(what),
                  "the path-traced mode's diffuse light is off the reference (%.3f at the median tile, %.3f at the "
                  "10th or 90th percentile)",
                  ctx.diffuse_median, ctx.diffuse_tails);
    check(std::fabs(env.median) <= ctx.diffuse_median && std::fabs(env.p10) <= ctx.diffuse_tails &&
              std::fabs(env.p90) <= ctx.diffuse_tails,
          what);
    check(env.dark >= 0.85 && env.dark <= 1.15,
          "the path-traced mode's diffuse light is off the reference in the darkest tenth of the tiles (15%)");
  } else {
    check(std::fabs(env.median) <= 0.03 && std::fabs(env.p10) <= 0.10 && std::fabs(env.p90) <= 0.10,
          "the path-traced mode's diffuse light is off the reference (3% at the median tile, 10% at the 10th or 90th "
          "percentile)");
    check(env.dark >= 0.85 && env.dark <= 1.15,
          "the path-traced mode's diffuse light is off the reference in the darkest tenth of the tiles (15%)");
  }
  {
    // The environment's pixels ours leaves dark where the reference has light: rays that start under something the
    // camera sees through (probes_common.hlsli, SafeRayOrigin).
    size_t dark = 0, held = 0;
    for (size_t r = 0; r < ref_pixels; ++r) {
      const size_t p = ref_pixel(r);
      if (!ctx.fits[p] || surfaces[r].character || surfaces[r].metal || !(ctx.ref[r * 4 + 3] > 0)) continue;
      const double theirs = Luminance(ctx.ref[r * 4], ctx.ref[r * 4 + 1], ctx.ref[r * 4 + 2]) / ctx.ref[r * 4 + 3];
      const float* v = diffuse.data() + p * 4;
      ++held;
      dark += theirs > 0 && (v[3] > 0 ? Luminance(v[0], v[1], v[2]) / v[3] : 0.0) < theirs * 0.1;
    }
    std::printf("  the environment's pixels with under a tenth of the reference's diffuse light: %zu of %zu (%.2f%%)\n",
                dark, held, held > 0 ? 100.0 * dark / held : 0.0);
    check(dark * 100 <= held, "more than 1% of the environment's pixels are dark where the reference has light");
  }
  if (diffuse_only) return end();
  size_t people = 0;
  for (size_t r = 0; r < ref_pixels; ++r)
    people += ctx.fits[ref_pixel(r)] && surfaces[r].character && !surfaces[r].metal;
  if (people >= 1024) {
    const Fitting them = ctx.fitting_report(
        "the characters' and props' diffuse light (100 cm traced, the cascades "
        "past it)",
        of_class(true, diffuse), false, nullptr, "pt_diffuse_characters");
    check(std::fabs(them.median) <= 0.10,
          "the path-traced mode's diffuse light on the characters and props is off "
          "the reference (10% at the median tile)");
  }

  const std::vector<float> theirs = ctx.specular_light();
  if (theirs.size() < ref_pixels * 8) {
    check(false, "--pt-reference: no specular reference");
    return end();
  }
  // Ours as the composite shows it (R times the game's factor, pre-exposed) and the reference's two runs' mean.
  const auto shown = [&](size_t r) {
    const float* s = specular.data() + ref_pixel(r) * 4;
    if (!(s[3] > 0)) return 0.0;
    const float* k = factor.data() + r * 4;
    return pre_exposure * Luminance(s[0] * k[0], s[1] * k[1], s[2] * k[2]) / s[3];
  };
  const auto reference = [&](size_t r) {
    const float* t = theirs.data() + r * 8;
    return Luminance(t[0] + t[4], t[1] + t[5], t[2] + t[6]) / 2;
  };
  double view_light = 0;
  for (size_t r = 0; r < ref_pixels; ++r)
    if (ctx.fits[ref_pixel(r)] && surfaces[r].lit) view_light += reference(r);
  struct Class {
    const char* name;
    std::function<bool(const Surface&)> in;
    bool checked;
  };
  const Class classes[] = {
      {"dielectrics with GGX rays of their own (roughness below 0.45)",
       [](const Surface& s) { return !s.character && s.own_rays && s.metallic < 0.10f; }, true},
      {"metals with GGX rays of their own (metallic from 0.10)",
       [](const Surface& s) { return !s.character && s.own_rays && s.metallic >= 0.10f; }, true},
      {"rough dielectrics, the diffuse ray reused, roughness 0.45-0.6",
       [](const Surface& s) { return !s.character && s.lit && !s.own_rays && s.roughness < 0.6f; }, false},
      {"rough dielectrics, the diffuse ray reused, roughness 0.6-0.8",
       [](const Surface& s) {
         return !s.character && s.lit && !s.own_rays && s.roughness >= 0.6f && s.roughness < 0.8f;
       },
       false},
      {"rough dielectrics, the diffuse ray reused, roughness 0.8-1",
       [](const Surface& s) { return !s.character && s.lit && !s.own_rays && s.roughness >= 0.8f; }, false},
      {"the characters' and props' metals (metallic from 0.10)",
       [](const Surface& s) { return s.character && s.lit && s.metallic >= 0.10f; }, false},
      {"the characters and props but their metals",
       [](const Surface& s) { return s.character && s.lit && s.metallic < 0.10f; }, false},
  };
  for (const Class& k : classes) {
    const auto in_class = [&](size_t r) { return k.in(surfaces[r]); };
    const ClassTiles t = class_tiles(in_class, shown, reference, 32, nullptr);
    double with_sample = 0;
    for (size_t r = 0; r < ref_pixels; ++r)
      if (ctx.fits[ref_pixel(r)] && in_class(r)) with_sample += specular[ref_pixel(r) * 4 + 3];
    const double p10 = Percentile(t.off, 0.1), median = Percentile(t.off, 0.5), p90 = Percentile(t.off, 0.9);
    std::printf(
        "  the specular light of %s: %zu of the reference's pixels, %.1f%% of the view's specular light, a sample in "
        "%.1f%% of their frames; in %zu tiles ours over the reference minus 1 at the 10th, 50th, 90th percentiles "
        "%+.3f %+.3f %+.3f; the sums %.3f\n",
        k.name, t.pixels, view_light > 0 ? 100.0 * t.reference / view_light : 0.0,
        t.pixels > 0 ? 100.0 * with_sample / (static_cast<double>(t.pixels) * frames) : 0.0, t.off.size(), p10, median,
        p90, t.reference > 0 ? t.ours / t.reference : 0.0);
    if (k.checked && t.off.size() >= 20)
      check(std::fabs(median) <= 0.05 && std::fabs(p10) <= 0.15 && std::fabs(p90) <= 0.15,
            std::string("the path-traced mode's specular light is off the reference (5% at the median tile, 15% at "
                        "the 10th or 90th percentile): ") +
                k.name);
  }

  // What Ray Reconstruction has to average: a pixel's deviation over the frames, the pixels' summed over their means'
  // sum (the light's own weighting), for each light and for the two as the composite adds them (one ray gives both
  // on the rough surfaces: their noise adds as it falls, not in quadrature).
  const auto frame_noise = [&](const char* name, const std::function<bool(const Surface&)>& in) {
    double deviation[3] = {0, 0, 0}, mean[3] = {0, 0, 0};
    for (size_t r = 0; r < ref_pixels; ++r) {
      const uint32_t n = noise.frames[r];
      if (!ctx.fits[ref_pixel(r)] || !in(surfaces[r]) || n < 2) continue;
      for (int k = 0; k < 3; ++k) {
        const double m = noise.sums[r * 6 + k * 2] / n;
        deviation[k] += std::sqrt(std::max(0.0, noise.sums[r * 6 + k * 2 + 1] / n - m * m) * n / (n - 1));
        mean[k] += m;
      }
    }
    std::printf(
        "  a frame's deviation over the mean, %s: the diffuse light %.3f, the specular light %.3f, the two as "
        "the composite adds them %.3f (the specular light %.1f%% of the two)\n",
        name, mean[0] > 0 ? deviation[0] / mean[0] : 0.0, mean[1] > 0 ? deviation[1] / mean[1] : 0.0,
        mean[2] > 0 ? deviation[2] / mean[2] : 0.0, mean[2] > 0 ? 100.0 * mean[1] / mean[2] : 0.0);
  };
  frame_noise("the environment's rough dielectrics (one ray for both lights)",
              [](const Surface& s) { return !s.character && s.lit && !s.own_rays; });
  frame_noise("the environment's dielectrics with GGX rays of their own",
              [](const Surface& s) { return !s.character && s.own_rays && s.metallic < 0.10f; });

  // As installed, the level against the bake (reported).
  std::vector<float> installed;
  if (!run(true, 43000, &installed, nullptr, nullptr)) return end();
  const std::vector<uint8_t>& bake = sample.expected(b_uav);
  const auto baked = [&](size_t r) {
    const size_t p = ref_pixel(r), q = (p / width * b_pitch + p % width) * 8;
    if (q + 8 > bake.size()) return 0.0;
    uint16_t h[4];
    memcpy(h, bake.data() + q, 8);
    return Luminance(ff7rt::test::HalfToFloat(h[0]), ff7rt::test::HalfToFloat(h[1]), ff7rt::test::HalfToFloat(h[2])) /
           pre_exposure;
  };
  const auto lit = [&](size_t r) {
    const float* v = installed.data() + ref_pixel(r) * 4;
    return v[3] > 0 ? Luminance(v[0], v[1], v[2]) / v[3] : 0.0;
  };
  std::vector<float> level_picture(size_t{tiles_x} * tiles_y * 3, 0.0f);
  const ClassTiles level = class_tiles(
      [&](size_t r) {
        return !surfaces[r].character && !surfaces[r].metal && installed[ref_pixel(r) * 4 + 3] > 0 && baked(r) > 0;
      },
      lit, baked, 64, &level_picture);
  std::printf(
      "  as installed (the characters and props in the first hop; no glow), the environment's diffuse "
      "light over the bake: in %zu tiles minus 1 at the 10th, 50th, 90th percentiles %+.3f %+.3f %+.3f; the sums "
      "%.3f\n",
      level.off.size(), Percentile(level.off, 0.1), Percentile(level.off, 0.5), Percentile(level.off, 0.9),
      level.reference > 0 ? level.ours / level.reference : 0.0);
  // The characters and props, whose rays their own shapes close.
  const ClassTiles level_c = class_tiles(
      [&](size_t r) { return surfaces[r].character && installed[ref_pixel(r) * 4 + 3] > 0 && baked(r) > 0; }, lit,
      baked, 32, nullptr);
  std::printf(
      "  as installed, the characters' and props' diffuse light over the bake: in %zu tiles minus 1 at the 10th, "
      "50th, 90th percentiles %+.3f %+.3f %+.3f; the sums %.3f\n",
      level_c.off.size(), Percentile(level_c.off, 0.1), Percentile(level_c.off, 0.5), Percentile(level_c.off, 0.9),
      level_c.reference > 0 ? level_c.ours / level_c.reference : 0.0);

  if (!ctx.images.empty()) {
    // At the reference's pixels, pre-exposed: the diffuse light, ours and the reference's; the specular light, ours as
    // the composite shows it and the reference's; a pixel a tile, the specular light's ratio on the environment and
    // our level over the bake.
    std::vector<float> ours_d(ref_pixels * 3, 0.0f), their_d(ours_d), ours_s(ours_d), their_s(ours_d);
    for (size_t r = 0; r < ref_pixels; ++r) {
      const size_t p = ref_pixel(r);
      for (int c = 0; c < 3; ++c) {
        if (diffuse[p * 4 + 3] > 0) ours_d[r * 3 + c] = pre_exposure * diffuse[p * 4 + c] / diffuse[p * 4 + 3];
        if (ctx.ref[r * 4 + 3] > 0) their_d[r * 3 + c] = pre_exposure * ctx.ref[r * 4 + c] / ctx.ref[r * 4 + 3];
        if (specular[p * 4 + 3] > 0)
          ours_s[r * 3 + c] = pre_exposure * specular[p * 4 + c] / specular[p * 4 + 3] * factor[r * 4 + c];
        their_s[r * 3 + c] = (theirs[r * 8 + c] + theirs[r * 8 + 4 + c]) / 2;
      }
    }
    std::vector<float> specular_picture(size_t{tiles_x} * tiles_y * 3, 0.0f);
    class_tiles([&](size_t r) { return !surfaces[r].character && surfaces[r].lit; }, shown, reference, 32,
                &specular_picture);
    WritePfm(ctx.images + "_pt_diffuse.pfm", ref_w, ref_h, ours_d);
    WritePfm(ctx.images + "_pt_diffuse_reference.pfm", ref_w, ref_h, their_d);
    // Which pixels the checks count as the environment's (where our scene fits the game's depth; red), the
    // characters' (green), metal (blue).
    std::vector<float> class_picture(ref_pixels * 3, 0.0f);
    for (size_t r = 0; r < ref_pixels; ++r) {
      class_picture[r * 3] = ctx.fits[ref_pixel(r)] && !surfaces[r].character && !surfaces[r].metal ? 1.0f : 0.0f;
      class_picture[r * 3 + 1] = surfaces[r].character ? 1.0f : 0.0f;
      class_picture[r * 3 + 2] = surfaces[r].metal ? 1.0f : 0.0f;
    }
    WritePfm(ctx.images + "_pt_classes.pfm", ref_w, ref_h, class_picture);
    WritePfm(ctx.images + "_pt_specular.pfm", ref_w, ref_h, ours_s);
    WritePfm(ctx.images + "_pt_specular_reference.pfm", ref_w, ref_h, their_s);
    WritePfm(ctx.images + "_pt_specular_tiles.pfm", tiles_x, tiles_y, specular_picture);
    WritePfm(ctx.images + "_pt_level_tiles.pfm", tiles_x, tiles_y, level_picture);
  }
  end();
}

}  // namespace ff7rt::probes_test
