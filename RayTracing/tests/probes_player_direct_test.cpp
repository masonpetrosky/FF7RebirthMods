// Path tracing's direct light (src/direct_light.hpp) on a real frame as the add-on records it at the game's composite
// (addon_passes_gi.cpp, AtCompositeDirect): by the composite's own bindings, with the frame's lamps, its sun and the
// view's marks. Our scene is the whole frame's (tests/gi_scene.hpp). Times, noise by what is lit, and that a cut's
// first frame is as bright as the frames after it. SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "direct_light.hpp"
#include "player_measures.hpp"
#include "probes_test.hpp"
#include "scene_fit.hpp"

namespace ff7rt::probes_test {
namespace {
// The pass's inputs as the game has them bound at its composite.
bool Bound(Context& ctx, direct_light::Inputs* in, std::string* why) {
  const test::DispatchHarness& composite = ctx.scene.composite;
  const auto handle = [&](const char* kind, uint32_t reg, D3D12_GPU_DESCRIPTOR_HANDLE* to) {
    uint32_t param = 0, slot = 0;
    if (!composite.SlotOf(kind, reg, 0, &param, &slot)) return false;
    *to = composite.SlotHandle(param, slot);
    return true;
  };
  in->view = composite.CbvAddress(1, 0);
  if (!handle("srv", 8, &in->depth) || !handle("srv", 3, &in->gbuffer_a) || !handle("srv", 4, &in->gbuffer_b) ||
      !handle("srv", 5, &in->gbuffer_c) || !handle("srv", 6, &in->gbuffer_d) || !handle("srv", 7, &in->gbuffer_e) ||
      !handle("srv", 10, &in->ao) || !handle("srv", 2, &in->thin_film) || !handle("uav", 0, &in->scene_color) ||
      in->view == 0) {
    *why = "one of the composite's bindings is not in the dump";
    return false;
  }
  const gi::LightInputs& scene = ctx.game_in;
  in->tlas = scene.tlas;
  in->records = scene.records;
  in->uv_soup = scene.uv_soup;
  in->masks = scene.masks;
  memcpy(in->alpha_limits, scene.alpha_limits, sizeof(in->alpha_limits));
  in->fit = scene_fit::Buffer()->GetGPUVirtualAddress();
  in->first_mover = scene.environment_instances;
  in->lamps = probes::LastLamps(&in->lamp_count);
  in->has_sun = true;
  memcpy(in->sun_rows, ctx.scene.sun_rows, sizeof(in->sun_rows));
  in->width = ctx.width;
  in->height = ctx.height;
  in->pre_exposure = ctx.pre_exposure;
  in->no_ssao = true;
  return true;
}

// Each pixel's light in nits (its luminance; `rgb`: added to it) from the pass's test form.
std::vector<float> Light(Context& ctx, ID3D12Resource* out, std::vector<float>* rgb, uint64_t* invalid) {
  const auto raw = ctx.gpu.ReadArray<float>(out, ctx.pixels * 4);
  std::vector<float> light(ctx.pixels);
  for (size_t p = 0; p < ctx.pixels && raw.size() >= ctx.pixels * 4; ++p) {
    const float* c = &raw[p * 4];
    const bool valid = c[0] >= 0 && c[1] >= 0 && c[2] >= 0 && std::isfinite(c[0] + c[1] + c[2]);
    *invalid += !valid;
    if (!valid) continue;
    light[p] = static_cast<float>(Luminance(c[0], c[1], c[2]));
    if (rgb != nullptr)
      for (int i = 0; i < 3; ++i) (*rgb)[p * 3 + i] += c[i];
  }
  return light;
}
}  // namespace

void MarkBright(Context& ctx) {
  test::DispatchHarness& composite = ctx.scene.composite;
  direct_light::Inputs in;
  if (!Bound(ctx, &in, &ctx.error) ||
      !composite.Run(composite.shader(), nullptr, &ctx.error, [&](ID3D12GraphicsCommandList* list) {
        scene_fit::MarkInputs marks = {in.depth, in.gbuffer_b, in.view,    ctx.width, ctx.height,
                                       in.tlas,  in.records,   in.uv_soup, in.masks};
        std::copy_n(in.alpha_limits, 3, marks.alpha_limits);
        marks.gbuffer_a = in.gbuffer_a;
        marks.gbuffer_c = in.gbuffer_c;
        scene_fit::RecordMarks(list, marks);
      }))
    ctx.check(false, "the bright surfaces were not marked: " + ctx.error);
}

// Three hundred lamps round the camera, where chance puts them: in the open, behind walls and in them. What a pixel
// does where it cannot ask every lamp, today's reservoirs and the tiles' lists (direct_guide.hlsli), against a lamp
// drawn anew each frame over many of them. Printed; the light alone is judged.
void RunCrowd(Context& ctx, direct_light::Inputs in, const std::vector<uint8_t>& kinds, bool profile) {
  test::DispatchHarness& composite = ctx.scene.composite;
  std::mt19937 random(7);
  const auto unit = [&] { return static_cast<float>(random() & 0xFFFFFF) / 16777216.0f; };
  std::vector<lamps::Lamp> crowd(300);
  for (lamps::Lamp& lamp : crowd) {
    lamp = {};
    lamp.position[0] = ctx.camera[0] + (unit() * 2 - 1) * 1500;
    lamp.position[1] = ctx.camera[1] + (unit() * 2 - 1) * 1500;
    lamp.position[2] = ctx.camera[2] + unit() * 500 - 150;
    lamp.inv_radius = 1.0f / (400 + 600 * unit());
    const float power = 20 * std::pow(100.0f, unit());
    lamp.color[0] = power * 1.3f, lamp.color[1] = power, lamp.color[2] = power * 0.6f;
    lamp.source_radius = 10;
    lamp.spot_cos = -2;
  }
  in.has_sun = false;
  in.lamp_count = static_cast<uint32_t>(crowd.size());
  in.lamps = probes::UploadLamps(crowd.data(), in.lamp_count, true, nullptr, ctx.camera);
  const auto frame = [&](const std::function<void(ID3D12GraphicsCommandList*)>& record) {
    const bool ran = composite.Run(composite.shader(), nullptr, &ctx.error, record);
    ctx.check(ran, "the crowd's light was not recorded: " + ctx.error);
    return ran;
  };
  constexpr const char* kForms[] = {"reference", "today's, Performance", "today's, Quality", "by the lists"};
  std::vector<double> reference;
  for (int form = profile ? 1 : 0; form < 4; ++form) {
    in.no_glossy_ris = form != 2;
    in.guided = form == 3;
    in.temporal = form != 0;
    in.test_out = 0;
    if (profile) {
      Timings timings;
      bool ok = timings.Init(ctx, {"crowd"});
      for (uint32_t f = 0; ok && f < Timings::kWarm + Timings::kCount; ++f) {
        in.frame = 63000 + f;
        in.fresh = f == 0;
        ok = frame([&](ID3D12GraphicsCommandList* list) {
          if (f >= Timings::kWarm) timings.Begin(list);
          direct_light::Record(list, in);
          if (f >= Timings::kWarm) timings.Mark();
        });
      }
      std::printf("crowd %s: ", kForms[form]);
      ctx.check(ok && timings.Report(ctx, true, form == 2), "invalid times of the crowd's light");
      continue;
    }
    ID3D12Resource* out = ctx.gpu.Uav(ctx.pixels * 16);
    in.test_out = out->GetGPUVirtualAddress();
    const uint32_t warm = form == 0 ? 0 : 32, frames = form == 0 ? 400 : 64;
    KindNoise grain(kinds, ctx.width, ctx.height);
    std::vector<double> sum(ctx.pixels);
    uint64_t invalid = 0;
    for (uint32_t f = 0; f < warm + frames; ++f) {
      in.frame = 64000 + f + form * 1000;
      in.fresh = f == 0;
      if (!frame([&](ID3D12GraphicsCommandList* list) { direct_light::Record(list, in); })) break;
      if (f < warm) continue;
      const std::vector<float> light = Light(ctx, out, nullptr, &invalid);
      for (size_t p = 0; p < ctx.pixels; ++p) sum[p] += light[p] / frames;
      if (form != 0) grain.Add(light);
    }
    out->Release();
    ctx.check(invalid == 0, "the crowd's light gave invalid pixels");
    if (form == 0) {
      reference = sum;
      continue;
    }
    grain.Report((std::string("crowd ") + kForms[form] + ", nits").c_str());
    // Each tile of 32 x 32 against the reference, and the whole view.
    std::vector<double> ratios;
    double whole = 0, want_whole = 0;
    for (uint32_t ty = 0; ty + 32 <= ctx.height; ty += 32)
      for (uint32_t tx = 0; tx + 32 <= ctx.width; tx += 32) {
        double got = 0, want = 0;
        for (uint32_t y = ty; y < ty + 32; ++y)
          for (uint32_t x = tx; x < tx + 32; ++x) {
            got += sum[size_t{y} * ctx.width + x];
            want += reference[size_t{y} * ctx.width + x];
          }
        whole += got, want_whole += want;
        if (want > 0) ratios.push_back(got / want);
      }
    std::sort(ratios.begin(), ratios.end());
    if (ratios.empty()) continue;
    const auto at = [&](double q) { return ratios[static_cast<size_t>(q * static_cast<double>(ratios.size() - 1))]; };
    std::printf("crowd %s over the reference: view %.4f, tiles %.4f %.4f %.4f (10%%, the median, 90%%)\n", kForms[form],
                whole / want_whole, at(0.1), at(0.5), at(0.9));
    ctx.check(std::fabs(whole / want_whole - 1) < 0.02, "the crowd's light is not the reference's");
  }
}

void RunPlayerDirect(Context& ctx, const std::vector<uint8_t>& kinds, bool profile, bool noise) {
  test::DispatchHarness& composite = ctx.scene.composite;
  direct_light::Inputs in;
  if (!Bound(ctx, &in, &ctx.error) || !direct_light::Initialize(ctx.gpu.device, ctx.width, ctx.height, &ctx.error)) {
    ctx.check(false, "the direct light did not start: " + ctx.error);
    return;
  }
  const auto frame = [&](const std::function<void(ID3D12GraphicsCommandList*)>& record) {
    const bool ran = composite.Run(composite.shader(), nullptr, &ctx.error, record);
    ctx.check(ran, "the direct light was not recorded: " + ctx.error);
    return ran;
  };
  const auto shown = std::count_if(kinds.begin(), kinds.end(), OfBody);
  // As it is in play in either preset, then by the tiles' lists (direct_guide.hlsli).
  for (int form : {0, 1, 2}) {
    const bool high = form == 1;
    in.no_glossy_ris = !high;
    in.guided = form == 2;
    if (in.guided) std::printf("by the tiles' lists:\n");
    in.test_out = 0;
    if (profile) {
      Timings timings;
      bool ok = timings.Init(ctx, {"direct"});
      for (uint32_t f = 0; ok && f < Timings::kWarm + Timings::kCount; ++f) {
        in.frame = 61000 + f;
        in.fresh = f == 0;
        ok = frame([&](ID3D12GraphicsCommandList* list) {
          if (f >= Timings::kWarm) timings.Begin(list);
          direct_light::Record(list, in);
          if (f >= Timings::kWarm) timings.Mark();
        });
      }
      ctx.check(ok && timings.Report(ctx, true, high), "invalid times of the direct light");
      continue;
    }
    ID3D12Resource* out = ctx.gpu.Uav(ctx.pixels * 16);
    in.test_out = out->GetGPUVirtualAddress();
    const uint32_t warm = noise ? 32 : 24, frames = noise ? 64 : 16;
    KindNoise grain(kinds, ctx.width, ctx.height);
    std::vector<float> mean(ctx.pixels * 3);
    uint64_t invalid = 0;
    double first = 0, later = 0;  // a body's light in a cut's first frame, and in the frames after
    for (uint32_t f = 0; f < warm + frames; ++f) {
      in.frame = 62000 + f;
      in.fresh = f == 0;
      in.cut = f == warm - 1;
      if (!frame([&](ID3D12GraphicsCommandList* list) { direct_light::Record(list, in); })) break;
      if (f + 1 < warm) continue;
      const std::vector<float> light = Light(ctx, out, f < warm ? nullptr : &mean, &invalid);
      for (size_t p = 0; p < ctx.pixels; ++p)
        if (OfBody(kinds[p])) (f < warm ? first : later) += light[p];
      if (f >= warm && noise) grain.Add(light);
    }
    out->Release();
    if (noise)
      grain.Report(in.guided ? "direct, by the lists, nits"
                   : high    ? "direct, PT Quality, nits"
                             : "direct, PT Performance, nits");
    if (noise && !ctx.images.empty()) {
      for (float& v : mean) v /= static_cast<float>(frames);
      WritePfm(ctx.images +
                   (in.guided ? "_guided"
                    : high    ? "_ptq"
                              : "_pt") +
                   "_direct.pfm",
               ctx.width, ctx.height, mean);
    }
    ctx.check(invalid == 0, "the direct light gave " + std::to_string(invalid) + " invalid pixels");
    // (Kalm's inn and the ship's hold have next to none there, in the game's own frame either.)
    const double nits = later / (static_cast<double>(frames) * static_cast<double>(std::max<ptrdiff_t>(shown, 1)));
    const double at_cut = later > 0 ? first * frames / later : 0;
    std::printf("direct light on characters: %.4f nits, in a cut's first frame %.4f of it\n", nits, at_cut);
    ctx.check(nits > 0.01 || !ctx.moving_set, "no direct light on any character");
    ctx.check(!(nits > 0.01) || std::fabs(at_cut - 1) < 0.03,
              "characters are not as bright in a cut's first frame as after it");
  }
  if (profile || noise) RunCrowd(ctx, in, kinds, profile);
  direct_light::Shutdown();
}

}  // namespace ff7rt::probes_test
