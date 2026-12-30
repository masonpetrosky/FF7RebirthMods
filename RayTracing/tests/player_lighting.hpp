// The player's lighting, by the passes the add-on records in the game, on a wall and what stands before it: ray
// tracing's effects alone and together, and path tracing. What a frame leaves the game's composite: our light where the
// rays bring it, the game's own where an effect is off or our scene does not fit.
// It needs no game files and no captures. SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "addon/lighting_profile.hpp"
#include "direct/direct_light.hpp"
#include "geometry/scene_fit.hpp"
#include "indirect/probes.hpp"
#include "lighting_sanity.hpp"
#include "own_rays.hpp"
#include "ray_lift.hpp"
#include "sky_buffer.hpp"
#include "water/reflections.hpp"

namespace ff7rt::test {

inline void CheckPlayerLighting(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, ID3D12Resource* depth,
                                ID3D12Resource* view, const LightingScenes& environment, const LightingScenes& actors) {
  using Microsoft::WRL::ComPtr;
  using namespace lighting;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  constexpr auto uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  constexpr auto half = DXGI_FORMAT_R16G16B16A16_FLOAT;
  constexpr auto bytes = DXGI_FORMAT_R8G8B8A8_UNORM;
  const size_t n = size_t{width} * height;
  // G-buffer along the wall: a polished half, the game's light black on a narrow strip of it, then rough
  // materials, skin, eyes and hair.
  std::vector<uint8_t> a(4 * n), b(4 * n), c(4 * n, 255), zero(4 * n), black(8 * n);
  std::vector<uint8_t> baked(8 * n), native_ssr(8 * n);
  // Normals that lie along the wall (-Y: hair, on the picture's right, still faces the camera), as at a head's edge.
  std::vector<uint8_t> along(4 * n, 128);
  for (size_t i = 0; i < n; ++i) {
    along[i * 4 + 1] = 0;
    const size_t x = i % width;
    a[i * 4 + 1] = a[i * 4 + 2] = a[i * 4 + 3] = 128;  // -X and dielectric
    b[i * 4 + 2] = x < width / 2 ? 18 : x < 5 * width / 8 ? 140 : 220;
    if (x >= 3 * width / 4 && x < 7 * width / 8) b[i * 4 + 2] = 110;  // between a mirror and a broad lobe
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
  auto b_marked = b;  // the same, all of it marked for the artists' own sun (game_surface.hlsli)
  for (size_t i = 0; i < n; ++i) b_marked[4 * i + 3] |= 32 | 16;
  auto b_cloth = b;  // the same, its ordinary surfaces of the model the game draws cloth with, and fur
  for (size_t i = 0; i < n; ++i)
    if (b[4 * i + 3] == 1) b_cloth[4 * i + 3] = 8;
  ComPtr<ID3D12Resource> normal, material, marked_material, cloth_material, base, empty, initial, diffuse, reflection,
      game, direct, dark, edge;
  normal.Attach(PixelTexture(gpu, a, width, height, bytes));
  edge.Attach(PixelTexture(gpu, along, width, height, bytes));
  material.Attach(PixelTexture(gpu, b, width, height, bytes));
  marked_material.Attach(PixelTexture(gpu, b_marked, width, height, bytes));
  cloth_material.Attach(PixelTexture(gpu, b_cloth, width, height, bytes));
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
  fit.Attach(gpu.Uav(scene_fit::BufferBytes(width, height)));
  wrong.Attach(gpu.Uav(scene_fit::BufferBytes(width, height), 1));
  sky.Attach(UploadSky(gpu, SkyWords(4)));
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 10,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  ComPtr<ID3D12DescriptorHeap> heap;
  if (!normal || !material || !marked_material || !cloth_material || !base || !empty || !initial || !diffuse ||
      !direct || !dark || !reflection || !game || !dummy || !fit || !wrong || !sky || !edge ||
      FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
    check(false, "the player's lighting: textures");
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
  for (auto* resource : {marked_material.Get(), edge.Get(), cloth_material.Get()}) {
    gpu.device->CreateShaderResourceView(resource, nullptr, cpu);
    cpu.ptr += stride;
  }
  const auto handle = [&](uint32_t i) {
    auto h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += uint64_t{i} * stride;
    return h;
  };

  std::string why;
  probes::Settings settings;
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
    check(false, "the player's lighting: pipelines and resize: " + why);
    return;
  }

  gi::LightInputs in;
  in.width = width;
  in.height = height;
  in.view = view->GetGPUVirtualAddress();
  in.depth = handle(0);
  in.gbuffer_a = handle(1);
  in.gbuffer_b = handle(2);
  in.gbuffer_d = handle(1);  // (hair's: the way out of the head)
  in.b = handle(5);
  in.records = in.uv_soup = in.masks = in.albedo_records = in.albedo_tiles = in.section_albedo = in.soup =
      dummy->GetGPUVirtualAddress();
  in.sky_level = sky->GetGPUVirtualAddress();
  // The words that the passes share, as the add-on gives them.
  if (!gi::Initialize(gpu.device, &why)) {
    check(false, "the light's words: " + why);
    return;
  }
  {
    gi::LevelSettings level;
    level.sky[0] = 3, level.sky[1] = 5, level.sky[2] = 7, level.mist = true;
    level.spread = {{0.5f, 0.25f}, 0.75f};
    gi::LightInputs given = in;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      gi::RecordSky(list, given, level);
      gi::RecordEnd(list);
    });
    const auto words = gpu.ReadArray<float>(gi::LevelBuffer(), 11);
    uint32_t known = 0;
    if (words.size() == 11) std::memcpy(&known, &words[3], 4);
    check(words.size() == 11 && words[0] == 3 && words[1] == 5 && words[2] == 7 && known == 1 && words[4] == 0.5f &&
              words[5] == 0.25f && words[6] == 0.75f && words[10] == 0,
          "the words that the passes share are not what they were given");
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
  // Different colour channels make the two visibility decisions independently measurable.
  // A practical point light and a spot of a fixture's size face the wall.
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
  fill.source_radius = 25;
  lamps::Lamp lights[2] = {};
  if (!lamps::FromUniforms(point, lights) || !lamps::FromUniforms(fill, lights + 1)) {
    check(false, "the synthetic lights did not reach the lamp list");
    return;
  }
  check(lights[0].extra == 0 && lights[1].extra == 0, "lamp classification");
  auto spot = fill;
  spot.source_radius = 40;
  lamps::Lamp wide = {}, shadowed = {};
  check(lamps::FromUniforms(spot, &wide) && wide.extra == 1, "a broad spotlight without shadows not known for one");
  spot.context_bits = 0x20000;
  check(lamps::FromUniforms(spot, &shadowed) && shadowed.extra == -1, "shadowed spotlight classified as fill");
  const uint32_t ids[] = {0, 1};
  sun.lamp_count = sun.prev_lamp_count = 2;
  sun.lamps = probes::UploadLamps(lights, 2);
  sun.lamp_remap = direct_light::UploadRemap(ids, 2, ids, 2);
  check(sun.lamps && sun.lamp_remap, "lamp grid and temporal remap");
  const float camera[3] = {};
  const auto half_at = [](const std::vector<uint8_t>& data, size_t i, size_t j) {
    uint16_t word;
    std::memcpy(&word, data.data() + 8 * i + 2 * j, 2);
    return HalfToFloat(word);
  };
  // What a frame's passes write to, as the game leaves it to them.
  const auto reset = [&](ID3D12GraphicsCommandList* list, ID3D12Resource* dst, ID3D12Resource* src,
                         D3D12_RESOURCE_STATES state) {
    compute::Transition(list, dst, state, D3D12_RESOURCE_STATE_COPY_DEST);
    compute::Transition(list, src, read, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(dst, src);
    compute::Transition(list, src, D3D12_RESOURCE_STATE_COPY_SOURCE, read);
    compute::Transition(list, dst, D3D12_RESOURCE_STATE_COPY_DEST, state);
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
    uint32_t frame = 0, shown = 0;
    enum class EffectTest { kMirror, kBounce, kPath, kSeparate, kJoint, kMixed };
    struct Run {
      EffectTest effect;
      float level = 1.0f;  // the player's lift of the bounced light
    };
    for (const Run& run :
         {Run{EffectTest::kMirror}, Run{EffectTest::kBounce}, Run{EffectTest::kPath}, Run{EffectTest::kSeparate},
          Run{EffectTest::kJoint}, Run{EffectTest::kMixed}, Run{EffectTest::kBounce}, Run{EffectTest::kPath},
          Run{EffectTest::kMirror}, Run{EffectTest::kJoint, 2.0f}, Run{EffectTest::kPath}}) {
      const auto effect = run.effect;
      settings.bounced_level = run.level;
      if (shown == 0) {
        // The probes know the place from the start.
        in.fit = fit->GetGPUVirtualAddress();
        in.tlas = scenes.clear;
        for (uint32_t i = 0; i < 2 * settings.periods[0]; ++i, ++frame) {
          in.frame = frame;
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->SetDescriptorHeaps(1, heap.GetAddressOf());
            probes::RecordBegin(list);
            probes::RecordUpdate(list, in, camera, frame, settings);
            probes::RecordBounceCache(list, in, i == 0);
            probes::RecordEnd(list);
          });
        }
      }
      const bool path = effect == EffectTest::kPath, gi_on = effect != EffectTest::kMirror,
                 spec = effect != EffectTest::kBounce;
      const bool joint = effect == EffectTest::kJoint || effect == EffectTest::kMixed;
      double mirrors_sky = 0;
      for (unsigned phase = 0; phase < 4; ++phase) {
        const bool valid = phase != 2, occluded = phase == 1, quality = phase == 1 || phase == 3;
        in.fit = sun.fit = (valid ? fit : wrong)->GetGPUVirtualAddress();
        in.tlas = sun.tlas = occluded ? scenes.blocked : scenes.clear;
        if (!moving && phase % 2 == 1) probes::SceneGrew();  // (the add-on's word that the environment is another)
        const bool glossy_quality = effect == EffectTest::kMixed ? !quality : quality;
        using probes::IndirectMode;
        const auto mode = !joint           ? IndirectMode::kPath
                          : glossy_quality ? IndirectMode::kRtGlossyQuality
                                           : IndirectMode::kRt;
        auto reflect = reflections::RrForm({});
        reflect.shared_sample = true;
        reflect.shared_depth = effect == EffectTest::kSeparate;
        reflect.held = path || joint || moving || frame == 0;
        reflect.velocity = true;
        reflect.smooth_one_hit = !quality;
        reflect.rough_one_hit = reflect.rougher_one_hit = true;
        reflect.character_rays = quality ? 4 : 2;
        reflect.character_reach = 3;
        for (unsigned k = 0; k < 12; ++k, ++frame, ++shown) {
          in.frame = sun.frame = frame;
          const bool cached = moving || shown < 144;
          reflect.fresh = sun.fresh = phase == 0 && k == 0;
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            reset(list, diffuse.Get(), initial.Get(), write);
            reset(list, reflection.Get(), game.Get(), read);
            reset(list, direct.Get(), dark.Get(), write);
            list->SetDescriptorHeaps(1, heap.GetAddressOf());
            probes::RecordBegin(list);
            probes::RecordUpdate(list, in, camera, frame, settings);
            probes::RecordBounceCache(list, in, frame == 0);
            if (path || joint) {
              check(probes::RecordPathIndirect(list, in, 2, reflections::Buffer()->GetGPUVirtualAddress(), true, false,
                                               0, false, quality ? 2 : 1, 0, k, mode),
                    "path lighting failed to record");
            } else if (gi_on) {
              check(
                  probes::RecordPixelLight(list, in, quality ? 2 : 1, quality ? 2 : 1, 0, quality ? 4 : 2, 3, 3u << 26,
                                           nullptr, nullptr, 0, true, 0, cached,
                                           reflect.shared_depth ? reflections::Buffer()->GetGPUVirtualAddress() : 0, k),
                  "RT GI failed to record");
            }
            if (spec) {
              auto li = in;
              li.b = {};
              li.velocity = handle(4);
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
            const auto counts = gpu.Read(probes::ListBuffer(), 12);
            uint32_t queue[3];
            std::memcpy(queue, counts.data(), sizeof(queue));
            check(queue[0] <= n && queue[1] + queue[2] <= n, "lighting work lists overlap");
            check(queue[2] == (3 * width / 4 - 5 * width / 8 - 1) * height, "wrong subsurface queue size");
          }
          if (!path && !joint && gi_on && cached && valid && (k == 0 || k == 5)) {
            const auto counts = gpu.Read(probes::ListBuffer(), 8);
            uint32_t q[2];
            std::memcpy(q, counts.data(), sizeof(q));
            check(q[0] <= n && q[1] <= n - q[0] && q[0] >= width / 8 * height, "bad GI character list bounds");
            check(q[1] == (3 * width / 4 - 5 * width / 8 - 1) * height, "wrong GI skin queue size");
            const auto entries = gpu.Read(probes::ListBuffer(), 4 * n, 16);  // (pixel_lists.hlsli, kPixelListAt)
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
            check(!misrouted, "invalid or repeated GI character sample, or the wrong ray budget");
          }
          if (spec && !path && !joint && valid && k == 5) {
            const auto both = gpu.Read(compare.Get(), 24 * n);
            check(!memcmp(both.data(), both.data() + 12 * n, 8 * n), "compacting the glossy rays changed the samples");
            check(!memcmp(both.data() + 8 * n, both.data() + 20 * n, 4 * n), "reflection hit distance changed");
          }
          const auto d = ReadTexture(gpu, diffuse.Get(), write, 8);
          const auto r = ReadTexture(gpu, reflection.Get(), read, 8);
          const auto l = ReadTexture(gpu, direct.Get(), write, 8);
          if (d.size() != n * 8 || r.size() != n * 8 || l.size() != n * 8) {
            check(false, "the player's lighting: readback");
            return;
          }
          if (!gi_on || !valid) check(d == baked, "diffuse changed despite off or failed fit");
          if (!spec || !valid) check(r == native_ssr, "reflection changed despite off or failed fit");
          if (!path || !valid) check(l == black, "direct light changed despite off or failed fit");
          size_t marked = 0, glossy = 0, bad = 0, sunlit = 0, fixture = 0, filled = 0;
          double reflected = 0, light = 0, unlit = 0;  // (unlit: that where the game's is black)
          // Every surface has a reflection of its own. Hair's is of the light round it, off its strands
          // (far_light.hlsli), where the two share a pass; apart from them it keeps the game's.
          const bool hair_traced = path || joint;
          double hair[2] = {};  // its reflection and its diffuse light
          for (size_t i = 0; i < n; ++i) {
            const size_t x = i % width;
            if (half_at(d, i, 3) >= 2) ++marked;
            if (x < width / 2 && half_at(r, i, 3) >= 2) ++glossy;
            const bool native = !std::memcmp(r.data() + 8 * i, native_ssr.data() + 8 * i, 8);
            if (x >= width / 2 && native != (!spec || !valid || (x >= 7 * width / 8 && !hair_traced))) ++bad;
            if (x >= 7 * width / 8) {
              hair[0] += half_at(r, i, 1);
              hair[1] += half_at(d, i, 1);
            }
            if (half_at(l, i, 0) > 0.01f) ++sunlit;
            if (half_at(l, i, 1) > 0.01f) ++fixture;
            if (half_at(l, i, 2) > 0.01f) ++filled;
            if (x < width / 2) reflected += half_at(r, i, 0);
            for (int j = 0; j < 3; ++j) {
              const float y = half_at(d, i, j);
              if (!std::isfinite(y) || !std::isfinite(half_at(r, i, j)) || !std::isfinite(half_at(l, i, j))) ++bad;
              if (y < 0) ++bad;
            }
            const float level = half_at(d, i, 0) * 0.2126f + half_at(d, i, 1) * 0.7152f + half_at(d, i, 2) * 0.0722f;
            light += level / static_cast<double>(n);
            if (x < width / 16) unlit += level / static_cast<double>(width / 16 * height);
          }
          if (bad || (gi_on && valid && marked < n * .98) || (spec && valid && glossy < n * .48) ||
              (path && valid && (occluded ? sunlit > n / 100 : sunlit < n * .75)))
            std::printf("effect %d phase %u: %zu lit by us, %zu glossy, %zu sunlit, %zu violations\n",
                        static_cast<int>(effect), phase, marked, glossy, sunlit, bad);
          check(!bad, "light that is no number or below zero, or a reflection by the wrong pass");
          if (gi_on && valid) check(marked >= n * .98, "diffuse did not run");
          if (spec && valid) {
            check(glossy >= n * .48, "polished surface not traced");
            // The strands lie along the wall and mirror what is before it, the sky's upper and lower half alike: nearly
            // what the wall itself gets, from the first frame of a switch on, and next to nothing behind the sheet.
            const double strands = hair[0] * 8 / n, falls = hair[1] * 8 / n;
            const bool mirrored =
                !hair_traced || (occluded ? strands < 0.7 * run.level : strands > 0.7 * falls && strands < 1.3 * falls);
            if (!mirrored) std::printf("  phase %u, frame %u: %.4f, %.4f\n", phase, k, strands, falls);
            check(mirrored, "hair does not mirror the light before it");
          }
          // What is shown is what the rays find: the open sky's light with nothing before the wall (4, and half of it
          // from below the horizon), also where the game has none, and hardly any with the sheet there.
          if (gi_on && valid && k >= 9) {
            if (k == 9 && phase < 2)
              std::printf("The player's light (%s) x%.0f, effect %d, %s: %.3f, and %.3f where the game's is black\n",
                          moving ? "moving" : "static", run.level, static_cast<int>(effect),
                          occluded ? "blocked" : "clear", light, unlit);
            const double least = occluded ? 0 : 2.4 * run.level, most = (occluded ? 1.2 : 3.2) * run.level;
            // (The strip is narrow, and has few rays.)
            const bool ok =
                light >= least && light < most && unlit < 1.2 * most && (occluded || unlit > 2.2 * run.level);
            if (!ok) std::printf("  phase %u, frame %u: %.3f, %.3f\n", phase, k, light, unlit);
            check(ok, "light at another level than the rays'");
          }
          // The polish mirrors the sky in the clear scene, and as much light as the blocker has with that before it.
          // Test both directions after the samples have settled, including the actor behind a moving wall.
          if (spec && valid && k >= 9) {
            const double mean = reflected / (n / 2);
            if (mean < 0.12 || (occluded ? mean > 0.6 * mirrors_sky : false))
              std::printf("  phase %u, frame %u: %.3f mirrored, of the sky's %.3f\n", phase, k, mean, mirrors_sky);
            check(mean > 0.12 && (!occluded || mean < 0.6 * mirrors_sky), "reflection did not follow the blocker");
            if (!occluded) mirrors_sky = mean;
          }
          if (path && valid) {
            check(occluded ? sunlit <= n / 100 : sunlit >= n * .75, "direct sun did not follow the blocker");
            check(occluded ? fixture <= n / 100 : fixture >= n / 4, "lamp did not follow the blocker");
            check(occluded ? filled <= n / 100 : filled >= n / 4, "the spot did not follow the blocker");
          }
        }
      }
    }
    std::printf(
        "The player's lighting (%s): %u DXR frames, %zu pixels each, RT alone, separate and combined, both PT "
        "presets\n",
        moving ? "moving" : "static", shown, n);
  }

  // Pictures of the wall with a character's sheet 30 cm before it (bodies' own rays reach it), by the same rays every
  // time: of what differs in the sky's level alone. (No update of the cascades between them, so that the hits' own
  // light alone differs.)
  settings.bounced_level = 1;
  in.environment_instances = 1;
  in.tlas = environment.body;
  in.fit = fit->GetGPUVirtualAddress();
  in.to_sun[0] = 0.005f;
  in.to_sun[1] = 0;
  in.to_sun[2] = 0.9999875f;
  for (float& lux : in.sun_color) lux = 70000;
  in.sky_level = sky->GetGPUVirtualAddress();
  const auto update = [&](uint32_t frames) {  // (the settings go to all passes with it)
    for (uint32_t i = 0; i < frames; ++i)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, heap.GetAddressOf());
        probes::RecordBegin(list);
        probes::RecordUpdate(list, in, camera, in.frame = 4999 - i, settings);
        if (frames > 1) probes::RecordBounceCache(list, in, i == 0);
        probes::RecordEnd(list);
      });
  };
  update(1);
  struct Picture {
    std::vector<uint8_t> diffuse, reflection;
  };
  const auto picture = [&](bool path, ID3D12Resource* level, bool marked, uint32_t k, bool cloth = false) {
    in.sky_level = level->GetGPUVirtualAddress();
    in.gbuffer_b = handle(cloth ? 9 : marked ? 7 : 2);
    in.frame = 5000 + k;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      reset(list, diffuse.Get(), initial.Get(), write);
      reset(list, reflection.Get(), game.Get(), read);
      list->SetDescriptorHeaps(1, heap.GetAddressOf());
      probes::RecordBegin(list);
      // Each fixture has its own scene. Reset the cache at its start and
      // advance the request lists once per picture as the add-on does.
      if (path) probes::RecordBounceCache(list, in, k == 0);
      auto reflect = reflections::RrForm({});
      reflect.shared_sample = reflect.velocity = reflect.smooth_one_hit = true;
      reflect.held = path || k == 0;
      reflect.rough_one_hit = reflect.rougher_one_hit = true;
      reflect.character_rays = 2;
      reflect.character_reach = 3;
      const auto shared = reflections::Buffer()->GetGPUVirtualAddress();
      check(path
                ? probes::RecordPathIndirect(list, in, 2, shared, true, false, 0, false, 1, 0, k,
                                             probes::IndirectMode::kPath)
                : probes::RecordPixelLight(list, in, 1, 1, 0, 2, 3, 3u << 26, nullptr, nullptr, 0, true, 0, true, 0, k),
            "a picture failed to record");
      auto li = in;
      li.b = {};
      li.velocity = handle(4);
      if (!path) reflections::RecordRays(list, li, reflect);
      check(reflections::RecordResolve(list, li, reflect, reflection.Get(), read, &why), why);
      probes::RecordEnd(list);
    });
    Picture made = {ReadTexture(gpu, diffuse.Get(), write, 8), ReadTexture(gpu, reflection.Get(), read, 8)};
    if (made.diffuse.size() != n * 8 || made.reflection.size() != n * 8) {
      check(false, "a picture's readback");
      made.diffuse.assign(n * 8, 0);
      made.reflection.assign(n * 8, 0);
    }
    return made;
  };
  const auto skin_or_hair = [&](size_t x) { return (x > 5 * width / 8 && x < 3 * width / 4) || x >= 7 * width / 8; };

  // Hair and fur on a character (far_light.hlsli; the cascades know nothing of the character). A card of its own
  // strands 5 cm before them takes nothing from them (but for the few rays that slant 20 cm to it), where one 30 cm off
  // takes its share, and cut-out cloth all, even all but touching them; skin loses by each. And from strands whose
  // normal lies along the head, as at its edge, the head takes nothing. Fur is of cloth's model, and the view's marks
  // say what it is (body_marks.hlsl): so marked it is lit as hair, and else the same card shuts the light out. An
  // ordinary surface so marked, a brow, loses by each card as the skin round it does.
  {
    ComPtr<ID3D12Resource> clothes, cloth, strand, strands;
    clothes.Attach(gpu.Upload(ClothesRecords(2)));
    cloth.Attach(gpu.Upload(ClothesMask(kCloth)));
    strand.Attach(gpu.Upload(ClothesMask(kStrand)));
    {
      std::vector<uint32_t> words(scene_fit::BufferBytes(width, height) / 4, 0u);
      std::fill_n(words.begin() + FF7RT_BODY_MARKS_AT, FF7RT_BODY_MARKS_ROW(width) * height, ~0u);
      strands.Attach(gpu.Default(words.data(), words.size() * 4, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    }
    if (!clothes || !cloth || !strand || !strands) {
      check(false, "a character's clothes and strands");
      return;
    }
    enum Coat { kPlain, kUnmarked, kFur, kBrow };  // what the wall's ordinary surfaces are
    struct Light {
      double hair = 0, mirrored = 0, skin = 0, wall = 0;
    };
    const auto light = [&](bool path, D3D12_GPU_VIRTUAL_ADDRESS tlas, ID3D12Resource* card, bool at_edge = false,
                           Coat coat = kPlain) {
      Light sum;
      in.tlas = tlas;
      if (card != nullptr) {
        in.records = clothes->GetGPUVirtualAddress();
        in.masks = card->GetGPUVirtualAddress();
        std::copy_n(kClothesLimits, 3, in.alpha_limits);
      }
      in.gbuffer_a = handle(at_edge ? 8 : 1);
      in.fit = (coat == kFur || coat == kBrow ? strands : fit)->GetGPUVirtualAddress();
      for (uint32_t k = 0; k < 8; ++k) {
        const Picture seen = picture(path, sky.Get(), false, k, coat == kUnmarked || coat == kFur);
        for (size_t i = 0; i < n; ++i) {
          const size_t x = i % width;
          if (x >= 7 * width / 8) {
            sum.hair += half_at(seen.diffuse, i, 1);
            sum.mirrored += half_at(seen.reflection, i, 1);
          } else {
            (skin_or_hair(x) ? sum.skin : sum.wall) += half_at(seen.diffuse, i, 1);
          }
        }
      }
      in.records = in.masks = dummy->GetGPUVirtualAddress();
      std::fill_n(in.alpha_limits, 3, 0u);
      in.gbuffer_a = handle(1);
      in.fit = fit->GetGPUVirtualAddress();
      return sum;
    };
    const float lux_before = in.sun_color[1];
    for (float& lux : in.sun_color) lux = 0;
    in.tlas = actors.clear;
    update(2 * settings.periods[0]);
    for (const bool path : {true, false}) {
      const Light open = light(path, actors.clear, nullptr), own = light(path, actors.near_card, nullptr),
                  far_card = light(path, actors.card, nullptr), hood = light(path, actors.near_card, cloth.Get()),
                  collar = light(path, actors.skin_card, cloth.Get()),
                  edge_on = light(path, actors.clear, nullptr, true),
                  no_head = light(path, actors.no_actor, nullptr, true);
      const auto says = [&](const char* what, const Light& l) {
        std::printf(" %s x%.3f (mirrored x%.3f), skin x%.3f;", what, l.hair / open.hair, l.mirrored / open.mirrored,
                    l.skin / open.skin);
      };
      std::printf("Hair, %s:", path ? "path tracing" : "ray tracing");
      says("its own card 5 cm off", own);
      says("30 cm off", far_card);
      says("cloth 5 cm off", hood);
      says("1 cm off", collar);
      says("at the head's edge", edge_on);
      says("there without the head", no_head);
      std::printf("\n");
      check(open.hair > 0 && std::abs(own.hair / open.hair - 1) < 0.03,
            "a character's own hair shades its strands twice");
      check(own.skin < 0.9 * open.skin && far_card.hair < 0.9 * open.hair, "hair that is no test: it shades nothing");
      check(hood.hair < 0.15 * open.hair && hood.skin < 0.15 * open.skin, "cut-out cloth lets light through");
      check(collar.hair < 0.06 * open.hair && collar.skin < 0.06 * open.skin,
            "light through cut-out cloth that all but touches the skin");
      check(std::abs(edge_on.hair / no_head.hair - 1) < 0.02 &&
                std::abs(edge_on.mirrored / no_head.mirrored - 1) < 0.02 && edge_on.skin < 0.8 * no_head.skin,
            "the head shades the strands at its edge");
      constexpr const char* kCoats[] = {"cloth", "cloth in the way of its light", "fur", "a brow"};
      double wall[4][4] = {};
      std::printf("Under a card of strands, %s:", path ? "path tracing" : "ray tracing");
      for (const Coat coat : {kUnmarked, kFur, kBrow}) {
        const double all = light(path, actors.clear, strand.Get(), false, coat).wall;
        wall[coat][0] = light(path, actors.near_card, strand.Get(), false, coat).wall / all;
        wall[coat][1] = light(path, actors.card, strand.Get(), false, coat).wall / all;
        wall[coat][2] = light(path, actors.near_card, cloth.Get(), false, coat).wall / all;
        std::printf(" %s 5 cm behind it x%.3f, 30 cm x%.3f, 5 cm behind cloth x%.3f;", kCoats[coat], wall[coat][0],
                    wall[coat][1], wall[coat][2]);
      }
      std::printf("\n");
      check(std::abs(wall[kFur][0] - 1) < 0.03 && wall[kFur][1] > 0.5 && wall[kFur][1] < 0.9 && wall[kFur][2] < 0.15,
            "fur is not lit as hair is");
      check(wall[kBrow][0] > 0.5 && wall[kBrow][0] < 0.9 && wall[kBrow][2] < 0.15, "a brow is not lit as skin is");
      check(wall[kUnmarked][0] < 0.15, "fur that is no test: its card shades nothing without a mark");
    }
    for (float& lux : in.sun_color) lux = lux_before;
    in.tlas = environment.body;
    update(1);
  }

  std::optional<OwnRays> own_rays(std::in_place);  // to the region's sun: pictures of the same rays, other skies

  // A broad reflection from the same four rays as the diffuse light. On the rough strip of a wall facing open sky,
  // check the mean and variance of the sky it mirrors.
  {
    in.tlas = environment.clear;
    probes::SetPathRays(4);
    settings.capture_tests = 8;  // the first ray alone
    update(1);
    const Picture first = picture(true, sky.Get(), false, 0);
    settings.capture_tests = 0;
    update(1);
    const Picture multi = picture(true, sky.Get(), false, 0);
    probes::SetPathRays(0);
    in.tlas = environment.body;
    update(1);
    size_t count = 0, indirect_changes = 0;
    double sums[2] = {}, squares[2] = {};
    for (size_t i = 0; i < n; ++i) {
      if (i % width < width / 2 || skin_or_hair(i % width)) continue;
      indirect_changes += std::memcmp(&first.diffuse[8 * i], &multi.diffuse[8 * i], 8) != 0;
      ++count;
      for (int j = 0; j < 2; ++j) {
        const double sky_weight = half_at((j == 0 ? first : multi).reflection, i, 1);
        sums[j] += sky_weight;
        squares[j] += sky_weight * sky_weight;
      }
    }
    const auto variance = [&](int j) { return squares[j] / count - std::pow(sums[j] / count, 2); };
    std::printf(
        "Rough reflections, %zu pixels, the sky from one ray %.4f, from four %.4f, variance %.4f -> %.4f, "
        "%zu diffuse changes\n",
        count, sums[0] / count, sums[1] / count, variance(0), variance(1), indirect_changes);
    check(indirect_changes == 0, "reusing diffuse rays changed the diffuse light");
    check(sums[0] > 0 && std::abs(sums[1] / sums[0] - 1) < 0.05, "rough reflections changed the sky's mean");
    check(variance(0) > 0 && variance(1) < 0.45 * variance(0), "rough reflections still use one ray of four");
  }

  // The eye (probes.hlsl, Eye; shown_light.hlsli): under a sky that lies at a hundredth of the picture's white it
  // adjusts all the way, at once after a cut and by the share of a frame's time in play; under one as bright as the
  // white, or one as dim as a night's however the game exposes it, not at all; and it closes all the way where the
  // exposure is one for the dark and the day a hundred times over its white. What a surface shows of the dim day is
  // raised by it, as far as it does not come near the white; the same with a test's raise given.
  {
    const float exposure = in.pre_exposure;
    for (float& lux : in.sun_color) lux = 0;
    in.tlas = environment.clear;
    ComPtr<ID3D12Resource> room, night;
    room.Attach(UploadSky(gpu, SkyWords(10)));
    night.Attach(UploadSky(gpu, SkyWords(0.004f)));
    const auto eye_at = [&](ID3D12Resource* level, float exposed, float share, float fixed, uint32_t frames) {
      in.sky_level = level->GetGPUVirtualAddress();
      in.pre_exposure = exposed;
      settings.eye_share = share, settings.eye_fixed = fixed;
      update(frames);
      const auto bytes = gpu.Read(probes::StateBuffer(), 16, probes::kEyeAt);
      float adjusted = 0;
      if (bytes.size() >= 4) std::memcpy(&adjusted, bytes.data(), 4);
      return adjusted;
    };
    const uint32_t round = 2 * settings.periods[0];
    probes::LightChanged();
    const float open = eye_at(sky.Get(), exposure / 16, 1, 0, round);
    const float closes = eye_at(sky.Get(), exposure * 64, 1, 0, 1);
    probes::LightChanged();
    eye_at(room.Get(), 0.001f, 1, 1, round);  // (what the probes have of it, before the eye looks)
    const float in_play = eye_at(room.Get(), 0.001f, 0.5f, 0, 1), cut = eye_at(room.Get(), 0.001f, 1, 0, 1);
    const auto level_of = [&](const Picture& seen) {
      double sum = 0;
      for (size_t i = 0; i < n; ++i) sum += half_at(seen.diffuse, i, 1);
      return sum / static_cast<double>(n);
    };
    const auto shows = [&](float times) {
      eye_at(room.Get(), 0.001f, 1, times, 1);
      return level_of(picture(true, room.Get(), false, 0));
    };
    const double plain = shows(1), raised = shows(4), by_itself = shows(0), dimmed = shows(0.25f);
    const auto raise = [&](double times) { return 1 + (times - 1) / (1 + (times - 1) * plain / 0.25); };
    probes::LightChanged();
    const float by_night = eye_at(night.Get(), 4, 1, 0, round);
    std::printf(
        "The eye: x%.2f under a bright sky, x%.2f half a frame's way into a dim room and x%.2f after a cut, x%.2f by "
        "night, x%.3f in a cave full of day; the day shown there x%.3f by four times (x%.3f), x%.3f by itself (x%.3f), "
        "x%.3f by a quarter\n",
        open, in_play, cut, by_night, closes, raised / plain, raise(4), by_itself / plain, raise(cut), dimmed / plain);
    check(std::fabs(closes / 0.125f - 1) < 0.02f, "how far the eye closes");
    check(std::fabs(dimmed / plain / 0.25 - 1) < 0.02, "a closed eye does not dim all of the day alike");
    check(open == 1 && by_night == 1, "the eye adjusts where there is nothing to adjust to");
    check(cut > 7.5f && cut <= 8.001f && std::fabs(in_play / std::sqrt(cut) - 1) < 0.05f, "how far the eye adjusts");
    check(std::fabs(raised / plain / raise(4) - 1) < 0.03 && std::fabs(by_itself / plain / raise(cut) - 1) < 0.03,
          "the day is shown otherwise than the eye has adjusted");
    settings.eye_share = 1, settings.eye_fixed = 0;
    in.pre_exposure = exposure;
    in.sky_level = sky->GetGPUVirtualAddress();
    for (float& lux : in.sun_color) lux = 70000;
    in.tlas = environment.body;
    probes::LightChanged();
    update(round);
  }

  // A low sun shines in between the wall and the sheet, onto the sheet. The wall's polish mirrors it, and skin, eyes
  // and hair on the wall get light off it: all of it, whatever the artists' mark on the picture's surfaces takes off in
  // the game (sun_scale.hlsli).
  for (const bool path : {true, false}) {
    double polish[2] = {}, bodies[2] = {};  // [marked]
    for (const bool marked : {false, true})
      for (uint32_t k = 0; k < 4; ++k) {
        const Picture seen = picture(path, sky.Get(), marked, k);
        for (size_t i = 0; i < n; ++i) {
          const size_t x = i % width;
          if (x < width / 2) polish[marked] += half_at(seen.reflection, i, 1);
          if (skin_or_hair(x)) bodies[marked] += half_at(seen.diffuse, i, 1);
        }
      }
    std::printf("The cast's sun, %s: the polish x%.4f where the artists dim it, bodies x%.4f\n",
                path ? "path tracing" : "ray tracing", polish[1] / polish[0], bodies[1] / bodies[0]);
    check(polish[0] > 0 && std::abs(polish[1] / polish[0] - 1) < 1e-3 && bodies[0] > 0 &&
              std::abs(bodies[1] / bodies[0] - 1) < 1e-3,
          "the artists' mark takes the sun off its cast");
  }
  own_rays.reset();

  // Our copy of the wall a little before the drawn one, as while the game streams its finer meshes in: the drawn wall
  // is lit as it is with ours in its place, by the lifts the pass finds there (src/indirect/ray_lift.hlsl), and by next
  // to nothing without them. (Hair is left alone: it is never the environment's.)
  {
    ComPtr<ID3D12Resource> lifts;
    lifts.Attach(gpu.Uav(scene_fit::BufferBytes(width, height)));
    if (!lifts) {
      check(false, "the ray lifts' buffer");
      return;
    }
    scene_fit::MarkInputs marks;
    marks.depth = in.depth;
    marks.gbuffer_a = in.gbuffer_a;
    marks.gbuffer_b = handle(2);
    marks.view = in.view;
    marks.width = width;
    marks.height = height;
    marks.tlas = environment.stale;
    marks.records = marks.uv_soup = marks.masks = dummy->GetGPUVirtualAddress();
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, heap.GetAddressOf());
      for (marks.frame = 0; marks.frame < 4; ++marks.frame) scene_fit::RecordMarks(list, marks);  // (asks_first.hlsli)
    });
    gpu.Run([&](ID3D12GraphicsCommandList* list) {  // (all but the verdict: here the scene fits)
      constexpr uint64_t kFrom = FF7RT_RAY_LIFTS_HEAD * 4;
      list->CopyBufferRegion(lifts.Get(), kFrom, scene_fit::Buffer(), kFrom,
                             scene_fit::BufferBytes(width, height) - kFrom);
    });
    enum Part { kSun, kLamp, kSpot, kBounced, kSky, kParts };
    constexpr const char* kNames[kParts] = {"the sun", "a lamp", "a spot", "bounced light", "the polish's sky"};
    struct Light {
      double parts[kParts] = {};
    };
    uint32_t frame = 6000;
    const auto arrives = [&](bool path, D3D12_GPU_VIRTUAL_ADDRESS tlas, ID3D12Resource* verdict) {
      Light sum;
      in.tlas = sun.tlas = tlas;
      in.fit = sun.fit = verdict->GetGPUVirtualAddress();
      for (uint32_t k = 0; k < 8; ++k) {
        const Picture seen = picture(path, sky.Get(), false, k);
        std::vector<uint8_t> lit;
        if (path) {
          sun.frame = frame++;
          sun.fresh = k == 0;
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            reset(list, direct.Get(), dark.Get(), write);
            list->SetDescriptorHeaps(1, heap.GetAddressOf());
            check(direct_light::Record(list, sun, &why), "path direct light: " + why);
          });
          lit = ReadTexture(gpu, direct.Get(), write, 8);
        }
        for (size_t i = 0; i < n; ++i) {
          const size_t x = i % width;
          if (x >= 7 * width / 8) continue;
          for (int c = 0; c < 3 && lit.size() == 8 * n; ++c) sum.parts[kSun + c] += half_at(lit, i, c);
          sum.parts[kBounced] += half_at(seen.diffuse, i, 1);
          if (x < width / 2) sum.parts[kSky] += half_at(seen.reflection, i, 1);
        }
      }
      return sum;
    };
    for (const bool path : {true, false}) {
      const Light right = arrives(path, environment.clear, fit.Get()),
                  shut = arrives(path, environment.stale, fit.Get()),
                  lifted = arrives(path, environment.stale, lifts.Get());
      std::printf("Our copy %.0f cm before the wall, %s:", kLiftStale, path ? "path tracing" : "ray tracing");
      for (int part = path ? kSun : kBounced; part < kParts; ++part) {
        const double with = lifted.parts[part] / right.parts[part], without = shut.parts[part] / right.parts[part];
        std::printf(" %s x%.3f (%.3f without the lifts);", kNames[part], with, without);
        check(right.parts[part] > 0 && std::abs(with - 1) < 0.03,
              std::string("behind our older copy of a wall: ") + kNames[part]);
        check(without < 0.1, std::string("an older copy of a wall that is no test: ") + kNames[part]);
      }
      std::printf("\n");
      // Light passes what the game draws from its front alone where it meets it from behind, and nothing else.
      const Light open = arrives(path, environment.skin, fit.Get()),
                  closed = arrives(path, environment.skin_shut, fit.Get());
      std::printf("A face with its back to the wall, %s:", path ? "path tracing" : "ray tracing");
      for (int part = path ? kSun : kBounced; part < kParts; ++part) {
        const double with = open.parts[part] / right.parts[part], without = closed.parts[part] / right.parts[part];
        std::printf(" %s x%.3f (%.3f drawn from both sides);", kNames[part], with, without);
        check(std::abs(with - 1) < 0.03, std::string("out through a one-sided face: ") + kNames[part]);
        // (Such a face stops a light; what bounces off it instead is far from the open sky's here.)
        check(part <= kSpot ? without < 0.1 : std::abs(without - 1) > 0.5,
              std::string("a face drawn from both sides that is no test: ") + kNames[part]);
      }
      std::printf("\n");
      // By a window before it as well as without it, by a crack not at all.
      const Light window = arrives(path, environment.window, fit.Get()),
                  day = arrives(path, environment.window_hull, fit.Get()),
                  slit = arrives(path, environment.crack, fit.Get()),
                  leak = arrives(path, environment.crack_hull, fit.Get());
      std::printf("A hull behind a lining, %s:", path ? "path tracing" : "ray tracing");
      for (int part = path ? kSun : kBounced; part < kParts; ++part) {
        const double by_window = day.parts[part] / window.parts[part], by_crack = leak.parts[part] / slit.parts[part];
        std::printf(" %s by a window x%.3f (%.3g), by a crack x%.3f (%.3g);", kNames[part], by_window,
                    window.parts[part], by_crack, slit.parts[part]);
        if (window.parts[part] > 0)
          check(std::abs(by_window - 1) < 0.1, std::string("in by a window: ") + kNames[part]);
        // (Light that comes by a wall is the lining's own here, whatever is behind it.)
        if (part <= kSpot)
          check(slit.parts[part] > 0 && by_crack < 0.01, std::string("in by a crack: ") + kNames[part]);
      }
      std::printf("\n");
    }
  }
}

}  // namespace ff7rt::test
