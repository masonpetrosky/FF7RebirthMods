// Exercise the actual in-game paths with a known bake and a synthetic DXR scene.
// This check is independent of game files and the archived RenderDoc captures.
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "direct_light.hpp"
#include "glow_shared.h"
#include "lighting_profile.hpp"
#include "lighting_sanity.hpp"
#include "probes.hpp"
#include "reflections.hpp"

namespace ff7rt::test {

inline void CheckGuidedLighting(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, ID3D12Resource* depth,
                                ID3D12Resource* view, const LightingScenes& environment, const LightingScenes& actors) {
  using Microsoft::WRL::ComPtr;
  using namespace lighting;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  constexpr auto uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  constexpr auto half = DXGI_FORMAT_R16G16B16A16_FLOAT;
  constexpr auto bytes = DXGI_FORMAT_R8G8B8A8_UNORM;
  const size_t n = size_t{width} * height;
  // G-buffer along the wall. A narrow black strip, a polished finish, rough
  // material, skin, eyes and hair. Keep the rough half on the game's complete reflection.
  std::vector<uint8_t> a(4 * n), b(4 * n), c(4 * n, 255), zero(4 * n), black(8 * n);
  std::vector<uint8_t> baked(8 * n), native_ssr(8 * n);
  for (size_t i = 0; i < n; ++i) {
    const size_t x = i % width;
    a[i * 4 + 1] = a[i * 4 + 2] = a[i * 4 + 3] = 128;  // -X and dielectric
    // The 0.55 strip has a weak ray and strong screen-space contact light.
    // Even a one-percent ray used to remove the entire native reflection.
    b[i * 4 + 2] = x < width / 2 ? 18 : x < 5 * width / 8 ? 140 : 220;
    if (x >= 3 * width / 4 && x < 7 * width / 8) b[i * 4 + 2] = 110;  // centre of the transition
    b[i * 4 + 3] = x >= 7 * width / 8 ? 7 : 1;
    // Unaligned strip of subsurface models. Exercise the internal list
    // boundary, and give the rough eye a nonzero sclera (never metal).
    if (x > 5 * width / 8 && x < 3 * width / 4) {
      constexpr uint8_t models[] = {3, 5, 9};
      b[i * 4 + 3] = models[i % 3];
      if (models[i % 3] == 9) b[i * 4] = 255;
    }
    for (size_t j = 0; j < 4; ++j) {
      const auto value = FloatToHalf(j == 3 ? 1.0f : x < width / 16 ? 0.0f : 2.0f);
      const auto ssr = FloatToHalf(j == 3 ? 0.25f : 0.5f);
      std::memcpy(&baked[8 * i + 2 * j], &value, 2);
      std::memcpy(&native_ssr[8 * i + 2 * j], &ssr, 2);
    }
  }
  ComPtr<ID3D12Resource> normal, material, base, empty, initial, diffuse, reflection, game, direct, dark;
  normal.Attach(PixelTexture(gpu, a, width, height, bytes));
  material.Attach(PixelTexture(gpu, b, width, height, bytes));
  base.Attach(PixelTexture(gpu, c, width, height, bytes));
  empty.Attach(PixelTexture(gpu, zero, width, height, bytes));
  initial.Attach(UploadTexture(gpu, half, width, height, {baked}));
  diffuse.Attach(UploadTextureArray(gpu, half, width, height, 1, 1, {baked}, uav, write));
  direct.Attach(UploadTextureArray(gpu, half, width, height, 1, 1, {black}, uav, write));
  dark.Attach(UploadTexture(gpu, half, width, height, {black}));
  reflection.Attach(UploadTexture(gpu, half, width, height, {native_ssr}));
  game.Attach(UploadTexture(gpu, half, width, height, {native_ssr}));
  ComPtr<ID3D12Resource> dummy, fit, wrong, sky;
  dummy.Attach(gpu.Upload(std::vector<uint32_t>(1024, 0)));
  fit.Attach(gpu.Uav(256, 0));
  wrong.Attach(gpu.Uav(256, 1));
  sky.Attach(gpu.Upload(std::vector<float>{4, 4, 4, 1, 0, 0, 0, 0}));
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 7,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  ComPtr<ID3D12DescriptorHeap> heap;
  if (!normal || !material || !base || !empty || !initial || !diffuse || !direct || !dark || !reflection || !game ||
      !dummy || !fit || !wrong || !sky || FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
    check(false, "guided lighting texture setup");
    return;
  }
  auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
  const auto stride = gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
  for (auto* resource : {depth, normal.Get(), material.Get(), base.Get(), empty.Get()}) {
    gpu.device->CreateShaderResourceView(resource, nullptr, cpu);
    cpu.ptr += stride;
  }
  for (auto* resource : {diffuse.Get(), direct.Get()}) {
    gpu.device->CreateUnorderedAccessView(resource, nullptr, nullptr, cpu);
    cpu.ptr += stride;
  }
  const auto handle = [&](uint32_t i) {
    auto h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += uint64_t{i} * stride;
    return h;
  };

  std::string why;
  probes::Settings settings;
  settings.bake_guided = true;
  settings.periods[0] = settings.periods[1] = settings.periods[2] = 64;
  settings.rays = 8;
  struct Shutdown {
    ~Shutdown() {
      direct_light::Shutdown();
      reflections::Shutdown();
      probes::Shutdown();
    }
  } shutdown;
  if (!probes::Initialize(gpu.device, probes::UpdatedCount(settings), settings.rays, &why) ||
      !reflections::Initialize(gpu.device, 1, 1, &why) || !direct_light::Initialize(gpu.device, 1, 1, &why) ||
      !reflections::EnsureSize(gpu.device, width, height, &why) ||
      !direct_light::EnsureSize(gpu.device, width, height, &why)) {
    check(false, "guided lighting pipelines and resize: " + why);
    return;
  }

  gi::LightInputs in;
  in.width = width;
  in.height = height;
  in.view = view->GetGPUVirtualAddress();
  in.depth = handle(0);
  in.gbuffer_a = handle(1);
  in.gbuffer_b = handle(2);
  in.b = handle(5);
  in.velocity = handle(4);
  in.records = in.uv_soup = in.masks = in.albedo_records = in.albedo_tiles = in.section_albedo = in.soup =
      dummy->GetGPUVirtualAddress();
  in.sky_level = sky->GetGPUVirtualAddress();
  // A fresh launch inside a covered room has no rays reaching the sky. The
  // median of B=2 at pre-exposure 4 is 0.5 in scene units. It must never become
  // a persisted outdoor sky. Uncover the plane and verify a real sky takes over.
  if (!gi::Initialize(gpu.device, &why)) {
    check(false, "GI calibration setup: " + why);
    return;
  }
  {
    gi::LevelSettings level;
    level.room_bake = true;
    level.min_votes = 8;
    gi::LightInputs measured = in;
    for (float& channel : measured.sun_color) channel = 70000;
    measured.dt = 0.125f;
    for (uint32_t phase = 0; phase < 4; ++phase) {
      measured.pre_exposure = phase == 2 ? 0.0005f : 4.0f;
      measured.tlas = phase == 2 ? environment.clear : environment.blocked;
      measured.environment_instances = phase == 2 ? 1 : 2;
      measured.fit = (phase == 0 ? wrong : fit)->GetGPUVirtualAddress();
      for (uint32_t i = 0; i < 64; ++i) {
        measured.frame = 64 * phase + i;
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->SetDescriptorHeaps(1, heap.GetAddressOf());
          gi::RecordSky(list, measured, level);
          gi::RecordEnd(list, measured);
        });
      }
      float rgb[3]{};
      uint32_t updates = 0;
      bool room = false;
      float guidance[3] = {};
      check(gi::ReadSky(rgb, &updates, &room, guidance), "sky readback");
      if (phase == 0) check(updates == 0 && !room, "wrong scene seeded the light");
      if (phase == 1) {
        check(room && updates == 0, "room must light immediately without becoming a sky fit");
        for (float v : rgb) check(v > 0.46f && v < 0.54f, "enclosed bake did not undo pre-exposure");
      }
      if (phase == 1 || phase == 3)
        check(guidance[0] > 0.46f && guidance[0] < 0.54f && guidance[1] < 0.0011f,
              "secondary sunlight swamped a dark room");
      if (phase == 2) {
        check(!room && updates > 0, "open view did not replace the indoor initialization");
        check(guidance[1] == 1 && guidance[2] == 1, "open daylight attenuated");
      }
      if (phase == 3) {
        check(rgb[0] > 3000 && !room && updates > 0, "observed sky lost on entering room");
        check(guidance[2] < 0.003f, "outdoor sky escaped into a dark room");
      }
      std::printf("Local bake %.4f, secondary sun %.6f, secondary sky %.6f\n", guidance[0], guidance[1], guidance[2]);
      std::printf("Calibration %u %.3f %.3f %.3f, room %d sky fits %u\n", phase, rgb[0], rgb[1], rgb[2], room, updates);
    }
  }
  gi::Shutdown();

  direct_light::Inputs sun;
  sun.width = width;
  sun.height = height;
  sun.view = in.view;
  sun.depth = in.depth;
  sun.gbuffer_a = in.gbuffer_a;
  sun.gbuffer_b = in.gbuffer_b;
  sun.gbuffer_c = sun.ao = handle(3);
  sun.gbuffer_d = sun.gbuffer_e = sun.thin_film = sun.velocity = handle(4);
  sun.scene_color = handle(6);
  sun.has_sun = sun.no_ssao = sun.check_prev_fit = true;
  sun.sun_rows[8] = 2;
  sun.sun_rows[12] = -1;
  sun.sun_rows[24] = 0.01f;
  // Different colour channels make the three visibility decisions independently measurable.
  // A practical point light and the game's broad unshadowed spotlight face the wall.
  lamps::GameUniforms point = {};
  point.inv_radius = 1.0f / 1600;
  point.color[1] = 550000;
  point.source_radius = 10;
  point.spot_angles[0] = -2;
  lamps::GameUniforms fill = point;
  fill.color[1] = 0;
  fill.color[2] = 2500000;
  fill.direction[0] = -1;
  fill.spot_angles[0] = 0.5f;
  fill.spot_angles[1] = 8;
  fill.source_radius = 40;
  lamps::Lamp lights[2] = {};
  if (!lamps::FromUniforms(point, lights) || !lamps::FromUniforms(fill, lights + 1)) {
    check(false, "the synthetic lights did not reach the lamp list");
    return;
  }
  check(lights[0].extra == 0 && lights[1].extra == 1, "lamp classification");
  auto spot = fill;
  spot.source_radius = 25;
  lamps::Lamp narrow = {}, shadowed = {};
  check(lamps::FromUniforms(spot, &narrow) && narrow.extra == 0, "small spotlight classified as fill");
  spot = fill;
  spot.context_bits = 0x20000;
  check(lamps::FromUniforms(spot, &shadowed) && shadowed.extra == 0, "shadowed spotlight classified as fill");
  const uint32_t ids[] = {0, 1};
  sun.lamp_count = sun.prev_lamp_count = 2;
  sun.lamps = probes::UploadLamps(lights, 2);
  sun.lamp_remap = direct_light::UploadRemap(ids, 2);
  check(sun.lamps && sun.lamp_remap, "lamp grid and temporal remap");
  const float camera[3] = {};
  const auto half_at = [](const std::vector<uint8_t>& data, size_t i, size_t j) {
    uint16_t word;
    std::memcpy(&word, data.data() + 8 * i + 2 * j, 2);
    return HalfToFloat(word);
  };

  // Bounce and temporal buffers survive repeated mode changes, a failed scene
  // fit, a reappearing blocker and another switch back to the game.
  probes::SetBounceCache(true);
  ComPtr<ID3D12Resource> compare;
  compare.Attach(gpu.Uav(24 * n));
  if (!compare) {
    check(false, "reflection comparison allocation");
    return;
  }
  for (bool moving : {false, true}) {
    const auto& scenes = moving ? actors : environment;
    in.environment_instances = moving ? 1 : 2;
    uint32_t frame = 0;
    enum class EffectTest { kMirror, kBounce, kPath, kSeparate, kJoint, kMixed };
    for (auto effect :
         {EffectTest::kMirror, EffectTest::kBounce, EffectTest::kPath, EffectTest::kSeparate, EffectTest::kJoint,
          EffectTest::kMixed, EffectTest::kBounce, EffectTest::kPath, EffectTest::kMirror}) {
      const bool path = effect == EffectTest::kPath, gi_on = effect != EffectTest::kMirror,
                 spec = effect != EffectTest::kBounce;
      const bool joint = effect == EffectTest::kJoint || effect == EffectTest::kMixed;
      for (unsigned phase = 0; phase < 4; ++phase) {
        const bool valid = phase != 2, occluded = phase == 1, quality = phase == 1 || phase == 3;
        in.fit = sun.fit = (valid ? fit : wrong)->GetGPUVirtualAddress();
        in.tlas = sun.tlas = occluded ? scenes.blocked : scenes.clear;
        sun.no_glossy_ris = !quality;
        const bool glossy_quality = effect == EffectTest::kMixed ? !quality : quality;
        using probes::IndirectMode;
        const auto mode = !joint           ? IndirectMode::kPath
                          : glossy_quality ? IndirectMode::kRtGlossyQuality
                                           : IndirectMode::kRt;
        auto reflect = reflections::RrForm({});
        reflect.guided = true;
        reflect.shared_depth = effect == EffectTest::kSeparate;
        reflect.held = path || joint || moving || frame == 0;
        reflect.velocity = true;
        reflect.smooth_one_hit = !quality;
        reflect.rough_one_hit = reflect.rougher_one_hit = true;
        reflect.character_rays = quality ? 4 : 2;
        reflect.character_reach = 3;
        for (unsigned k = 0; k < 12; ++k, ++frame) {
          in.frame = sun.frame = frame;
          const bool cached = moving || frame < 144;
          reflect.fresh = sun.fresh = phase == 0 && k == 0;
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            const auto reset = [&](ID3D12Resource* dst, ID3D12Resource* src, D3D12_RESOURCE_STATES state) {
              compute::Transition(list, dst, state, D3D12_RESOURCE_STATE_COPY_DEST);
              compute::Transition(list, src, read, D3D12_RESOURCE_STATE_COPY_SOURCE);
              list->CopyResource(dst, src);
              compute::Transition(list, src, D3D12_RESOURCE_STATE_COPY_SOURCE, read);
              compute::Transition(list, dst, D3D12_RESOURCE_STATE_COPY_DEST, state);
            };
            reset(diffuse.Get(), initial.Get(), write);
            reset(reflection.Get(), game.Get(), read);
            reset(direct.Get(), dark.Get(), write);
            list->SetDescriptorHeaps(1, heap.GetAddressOf());
            probes::RecordBegin(list);
            probes::RecordUpdate(list, in, camera, frame, settings);
            probes::RecordBounceCache(list, in, frame == 0);
            if (path || joint) {
              check(probes::RecordPathIndirect(list, in, 2, reflections::Buffer()->GetGPUVirtualAddress(), true, true,
                                               false, 0, true, quality ? 2 : 1, 0, k, mode),
                    "path lighting failed to record");
            } else if (gi_on) {
              check(
                  probes::RecordPixelLight(list, in, quality ? 2 : 1, quality ? 2 : 1, 0, quality ? 4 : 2, 3, true,
                                           3u << 26, nullptr, nullptr, 0, true, 0, cached,
                                           reflect.shared_depth ? reflections::Buffer()->GetGPUVirtualAddress() : 0, k),
                  "RT GI failed to record");
            }
            if (gi_on) probes::RecordFloor(list, in, false);
            if (spec) {
              auto li = in;
              li.b = {};
              if (!path && !joint) {
                const auto capture = [&](size_t at) {
                  auto* buffer = reflections::Buffer();
                  compute::Transition(list, buffer, write, D3D12_RESOURCE_STATE_COPY_SOURCE);
                  list->CopyBufferRegion(compare.Get(), at, buffer, 288 + 4 * n, 8 * n);
                  list->CopyBufferRegion(compare.Get(), at + 8 * n, buffer, 288 + 44 * n, 4 * n);
                  compute::Transition(list, buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, write);
                };
                reflections::RecordRays(list, li, reflect);
                if (valid && k == 5) {
                  capture(12 * n);
                  auto original = reflect;
                  original.compact = original.shared_depth = false;
                  reflections::RecordRays(list, li, original);
                  capture(0);
                }
              }
              const bool ok = reflections::RecordResolve(list, li, reflect, reflection.Get(), read, &why);
              check(ok, "reflection resolve: " + why);
            }
            if (path) {
              const bool ok = direct_light::Record(list, sun, &why);
              check(ok, "path direct light: " + why);
            }
            probes::RecordEnd(list);
          });
          if ((path || joint) && valid && k == 5) {
            const auto counts = gpu.Read(probes::FloorBuffer(), 12, probes::kFloorBytes);
            uint32_t queue[3];
            std::memcpy(queue, counts.data(), sizeof(queue));
            check(queue[0] <= n && queue[1] + queue[2] <= n, "lighting work lists overlap");
            check(queue[2] == (3 * width / 4 - 5 * width / 8 - 1) * height, "wrong subsurface queue size");
          }
          if (!path && !joint && gi_on && cached && valid && (k == 0 || k == 5)) {
            const auto counts = gpu.Read(probes::FloorBuffer(), 8, probes::kFloorBytes);
            uint32_t q[2];
            std::memcpy(q, counts.data(), sizeof(q));
            check(q[0] <= n && q[1] <= n - q[0] && q[0] >= width / 8 * height, "bad GI character list bounds");
            check(q[1] == (3 * width / 4 - 5 * width / 8 - 1) * height, "wrong GI skin queue size");
            const auto entries = gpu.Read(probes::FloorBuffer(), 4 * n, probes::GlowSeenAt() + FF7RT_GLOW_SEEN_BYTES);
            std::vector<bool> seen(n);
            size_t misrouted = 0;
            for (size_t slot = 0; slot < n; ++slot) {
              if (slot >= q[0] && n - slot > q[1]) continue;
              uint32_t entry = 0;
              std::memcpy(&entry, entries.data() + 4 * slot, 4);
              const uint32_t x = entry & 32767u, y = (entry >> 15) & 32767u;
              const size_t i = size_t{y} * width + x;
              if (x >= width || y >= height || entry >> 30 != 1 || seen[i]) {
                ++misrouted;
                continue;
              }
              seen[i] = true;
              const auto model = b[4 * i + 3];
              if ((model == 3 || model == 5 || model == 9) != (slot >= q[0])) ++misrouted;
            }
            check(!misrouted, "invalid or repeated GI character sample, floor channel or ray budget");
          }
          if (!moving && effect == EffectTest::kJoint && phase == 0 && k == 11) {
            // Compare every stored fallback to its source lobes, including
            // negative differences, cells without any light and the torus seam.
            using namespace probes;
            const auto cells = gpu.Read(FloorBuffer(), kFloorCells * kFloorCellBytes, 16);
            const auto means = gpu.Read(FloorBuffer(), kFloorCells * 16, kFloorMeanAt);
            size_t populated = 0, wrong_mean = 0;
            for (size_t cell = 0; cell < kFloorCells; ++cell) {
              float v[4], mean[4] = {};
              for (size_t face = 0; face < kFloorBins; ++face) {
                std::memcpy(v, cells.data() + cell * kFloorCellBytes + (1 + face) * 16, 16);
                if (!(v[3] > 0)) continue;
                for (int j = 0; j < 3; ++j) mean[j] += std::max(0.0f, v[j]);
                ++mean[3];
              }
              if (mean[3]) ++populated;
              std::memcpy(v, means.data() + cell * 16, 16);
              for (int j = 0; j < 3; ++j) mean[j] /= std::max(1.0f, mean[3]);
              for (int j = 0; j < 4; ++j)
                if (!(std::abs(v[j] - mean[j]) <= 1e-5f * std::max(1.0f, mean[j]))) ++wrong_mean;
            }
            std::printf("Bake fallback cells: %zu populated of %u, %zu channel errors\n", populated, kFloorCells,
                        wrong_mean);
            check(populated > 0 && wrong_mean == 0, "stored floor fallback");
          }
          if (spec && !path && !joint && valid && k == 5) {
            const auto raw = gpu.Read(compare.Get(), 24 * n);
            check(!memcmp(raw.data(), raw.data() + 12 * n, 8 * n), "compacting the glossy rays changed the samples");
            check(!memcmp(raw.data() + 8 * n, raw.data() + 20 * n, 4 * n), "reflection hit distance changed");
          }
          const auto d = ReadTexture(gpu, diffuse.Get(), write, 8);
          const auto r = ReadTexture(gpu, reflection.Get(), read, 8);
          const auto l = ReadTexture(gpu, direct.Get(), write, 8);
          if (d.size() != n * 8 || r.size() != n * 8 || l.size() != n * 8) {
            check(false, "guided lighting readback");
            return;
          }
          if (!gi_on || !valid) check(d == baked, "diffuse changed despite off or failed fit");
          if (!spec || !valid) check(r == native_ssr, "reflection changed despite off or failed fit");
          if (!path || !valid) check(l == black, "direct light changed despite off or failed fit");
          size_t marked = 0, glossy = 0, bad = 0, sunlit = 0, fixture = 0, filled = 0;
          size_t blended = 0, band = 0;
          double reflected = 0;
          for (size_t i = 0; i < n; ++i) {
            const size_t x = i % width;
            if (half_at(d, i, 3) == 3) ++marked;
            if (x < width / 2 && half_at(r, i, 3) >= 2) ++glossy;
            if (x >= width / 2) {
              const bool native = !std::memcmp(r.data() + 8 * i, native_ssr.data() + 8 * i, 8);
              if (spec && valid && x >= 3 * width / 4 && x < 7 * width / 8) {
                ++band;
                blended += !native;
                if (!native && half_at(r, i, 3) < 2) ++bad;
              } else if (!native) ++bad;
            }
            if (half_at(l, i, 0) > 0.01f) ++sunlit;
            if (half_at(l, i, 1) > 0.01f) ++fixture;
            if (half_at(l, i, 2) > 0.01f) ++filled;
            if (x < width / 2) reflected += half_at(r, i, 0);
            for (int j = 0; j < 3; ++j) {
              const float y = half_at(d, i, j);
              if (!std::isfinite(y) || !std::isfinite(half_at(r, i, j)) || !std::isfinite(half_at(l, i, j))) ++bad;
              if (x < width / 16 ? y != 0 : y < 0) ++bad;
            }
            const float level = half_at(d, i, 0) * 0.2126f + half_at(d, i, 1) * 0.7152f + half_at(d, i, 2) * 0.0722f;
            if (x >= width / 16 && (level < (path ? 1.499f : 1.63f) || level > (path ? 3.501f : 3.101f))) ++bad;
          }
          if (bad || (gi_on && valid && marked < n * .98) || (spec && valid && glossy < n * .48) ||
              (path && valid && (occluded ? sunlit > n / 100 : sunlit < n * .75)))
            std::printf("effect %d phase %u: %zu guided, %zu glossy, %zu sunlit, %zu violations\n",
                        static_cast<int>(effect), phase, marked, glossy, sunlit, bad);
          check(!bad, "guidance, finiteness or rough-surface failure");
          if (gi_on && valid) check(marked >= n * .98, "diffuse did not run");
          if (spec && valid) {
            check(glossy >= n * .48, "polished surface not traced");
            check(band && blended > .40 * band && blended < .56 * band, "wrong share of rough reflections");
          }
          // The polish faces the sky in the clear scene. A hit replaces the
          // capture with light from the blocker. Test both directions after
          // the samples have settled, including the actor behind a moving wall.
          if (spec && valid && k >= 9) {
            const double mean = reflected / (n / 2);
            check(occluded ? mean > 0.12 : mean < 0.02, "reflection did not follow the blocker");
          }
          if (path && valid) {
            check(occluded ? sunlit <= n / 100 : sunlit >= n * .75, "direct sun did not follow the blocker");
            check(occluded ? fixture <= n / 100 : fixture >= n / 4, "lamp did not follow the blocker");
            check(filled >= n / 4, "authored spotlight occluded");
          }
        }
      }
    }
    std::printf(
        "Guided lighting (%s): %u DXR frames, %zu pixels each, RT alone, separate and combined, both PT presets\n",
        moving ? "moving" : "static", frame, n);
  }
}

}  // namespace ff7rt::test
