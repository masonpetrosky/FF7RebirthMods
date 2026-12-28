// The player's lighting, by the passes the add-on records in the game, on a wall and what stands before it: ray
// tracing's effects alone and together, and path tracing. What a frame leaves the game's composite: our light where the
// rays bring it, a share of the artists' under it, the game's own where an effect is off or our scene does not fit.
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

#include "bake_cells.hpp"
#include "bake_grid.hpp"
#include "direct_light.hpp"
#include "fill_mark.h"
#include "glow_shared.h"
#include "lighting_profile.hpp"
#include "lighting_sanity.hpp"
#include "own_rays.hpp"
#include "probes.hpp"
#include "ray_lift.hpp"
#include "reflections.hpp"
#include "scene_fit.hpp"
#include "sky_buffer.hpp"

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
  // G-buffer along the wall: a polished half, the bake black on a narrow strip of it, then rough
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
  auto b_marked = b;  // the same, all of it marked for the artists' own sun and ambient light (game_surface.hlsli)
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
  // The sky's level (sky_level.hlsli): 4 nits all over; of the sun `taken` off the marked cast and `region` off all
  // within the region; the least light of a room a share `fill` of the artists', `dim` of theirs left on marked
  // surfaces.
  const auto level_words = [](float fill, float taken = 0, float region = 0, float dim = 1) {
    return std::vector<float>{4, 4, 4, 1, 0, 0, 0, 0, 0, 0, taken, region, fill, dim, 0, 0};
  };
  const auto make_level = [&](std::vector<float> words) {
    words.resize(32, 0.0f);  // (and no grid of the bake: bake_grid.h, its header)
    return UploadSky(gpu, words);
  };
  sky.Attach(make_level(level_words(0)));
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
  // A fresh launch inside a covered room has no rays reaching the sky. Until some do
  // it is a clear one for the sun, which must never become a persisted outdoor sky;
  // of it and of the sun a room gets what its bake allows (the median of B=2 at
  // pre-exposure 4 is 0.5 in scene units). Uncover the plane and verify a real sky takes over.
  if (!gi::Initialize(gpu.device, &why)) {
    check(false, "GI calibration setup: " + why);
    return;
  }
  {
    float measured_sky = 0;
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
      float guidance[4] = {};
      check(gi::ReadSky(rgb, &updates, &room, guidance), "sky readback");
      if (phase == 0) check(updates == 0 && !room, "wrong scene seeded the light");
      if (phase == 1) {
        check(room && updates == 0, "room must light immediately without becoming a sky fit");
        const float sky_there = (0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2]) * guidance[2];
        check(sky_there > 16 * 0.46f && sky_there < 16 * 0.54f, "a clear sky swamped a dark room");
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
        measured_sky = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
      }
      std::printf("Local bake %.4f, secondary sun %.6f, secondary sky %.6f\n", guidance[0], guidance[1], guidance[2]);
      std::printf("Calibration %u %.3f %.3f %.3f, room %d sky fits %u\n", phase, rgb[0], rgb[1], rgb[2], room, updates);
    }

    // The daylight as the sky's level leaves it, under the same covered plane and after that day outside. With the
    // bake's grid each place judges its own (tests/bake_light.hpp), and here nothing is held back. Without one the view
    // is judged by its bake (gi.hlsl, OpenToDay): a cave's keeps the ceilings, a room's by day has none.
    struct Place {
      const char* name;
      float bake, sun;
      bool grid;
      float sun_gain, sky_gain;
    };
    const auto measure = [&](const Place& p, float rgb[3], float guidance[4], bool* room, uint32_t* updates,
                             uint32_t frames = 80, bool open = false) {
      gi::LevelSettings here = level;
      here.day_cap = p.grid ? bake_grid::kDayMore : 0;
      gi::LightInputs under = measured;
      under.pre_exposure = 2 / p.bake;
      under.tlas = open ? environment.clear : environment.blocked;
      under.environment_instances = open ? 1 : 2;
      for (float& channel : under.sun_color) channel = p.sun;
      for (uint32_t i = 0; i < frames; ++i) {
        under.frame = 1000 + i;
        here.forget = level.forget && i == 0;
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->SetDescriptorHeaps(1, heap.GetAddressOf());
          gi::RecordSky(list, under, here);
          gi::RecordEnd(list, under);
        });
      }
      check(gi::ReadSky(rgb, updates, room, guidance), "sky readback");
    };
    const auto near_to = [](float value, float wanted) { return value > wanted * 0.85f && value < wanted * 1.15f; };
    for (const Place& p :
         {Place{"a cave", 1, 70000, false, 128 / 70000.0f, 16 / measured_sky},
          Place{"a cave, by place", 1, 70000, true, 1, 1}, Place{"a room by day", 67, 70000, false, 1, 1},
          Place{"a room with no sun", 11, 0, false, 1, 16 * 11 / measured_sky},
          Place{"a room at dusk, by place", 11, 20000, true, 1, 1}}) {
      float rgb[3]{}, guidance[4]{};
      uint32_t updates = 0;
      bool room = false;
      measure(p, rgb, guidance, &room, &updates);
      const float in_open = p.sun / 3.14159265f + measured_sky;
      std::printf("Daylight in %s: bake %.3g nits, sun x%.4g (%.4g), sky x%.4g (%.4g), %.4g nits in the open (%.4g)\n",
                  p.name, guidance[0], guidance[1], p.sun_gain, guidance[2], p.sky_gain, guidance[3], in_open);
      check(near_to(guidance[1], p.sun_gain) && near_to(guidance[2], p.sky_gain), std::string("daylight in ") + p.name);
      check(near_to(guidance[3], in_open), std::string("the light outside of ") + p.name);
      check(updates > 0 && rgb[0] > 3000, "the sky seen outside is kept indoors");
    }
    // Another sun, another sky: a load from the day to a night. In a room it is a clear sky for the moon at once; under
    // the open sky the night's own is there with the first votes, and the day's as soon when it is back.
    {
      float rgb[3]{}, guidance[4]{};
      uint32_t updates = 0;
      bool room = false;
      const auto say = [&](const char* what) {
        std::printf("The sky %s: %.4g %.4g %.4g nits, %u fits, room %d, x%.4g\n", what, rgb[0], rgb[1], rgb[2], updates,
                    room, guidance[2]);
      };
      measure({"a room by night", 11, 2, true, 1, 1}, rgb, guidance, &room, &updates, 8);
      say("of a room by night");
      check(room && updates == 0 && near_to(rgb[0], 0.12f) && near_to(rgb[2], 0.21f) && guidance[2] == 1,
            "the day's sky stands over a room by night");
      for (const auto& [what, sun, bake, sky_red] :
           {std::tuple{"seen by night", 2.0f, 0.5f, 0.685f}, std::tuple{"seen by a dark night", 0.1f, 0.02f, 0.0274f},
            std::tuple{"seen by day again", 70000.0f, 4000.0f, 5480.0f},
            std::tuple{"with no sun drawn", 0.0f, 4000.0f, 5480.0f}}) {
        for (const bool grid : {true, false}) {
          measure({what, bake, sun, grid, 1, 1}, rgb, guidance, &room, &updates, 16, true);
          say((std::string(what) + (grid ? "" : ", no grid")).c_str());
          check(!room && updates > 0 && rgb[0] > 0.9f * sky_red && rgb[0] < 1.1f * sky_red,
                std::string("another sun keeps the last one's sky: ") + what);
        }
      }
      // A night that draws no sun at all, straight after that day: its bake tells, on the first frame, and the day is
      // there as soon when it is back. Lamps make a night too bright for that. There the view's having come from far
      // off tells, and nothing else does: a room by day whose sun is not drawn looks no different.
      for (const auto& [what, sun, bake, arriving, sky_red] :
           {std::tuple{"in a night without a sun", 0.0f, 0.2f, false, 0.274f},
            std::tuple{"when the day is back", 70000.0f, 4000.0f, false, 5480.0f},
            std::tuple{"among lamps and no sun", 0.0f, 40.0f, false, 4000.0f},
            std::tuple{"among lamps after a cut from far off", 0.0f, 40.0f, true, 54.8f},
            std::tuple{"by day after such a cut, its sun not drawn yet", 0.0f, 4000.0f, true, 5480.0f}}) {
        level.arriving = arriving;
        measure({what, bake, sun, true, 1, 1}, rgb, guidance, &room, &updates, 16, true);
        level.arriving = false;
        say(what);
        check(!room && updates > 0 && rgb[0] > (sky_red == 4000 ? 0.5f : 0.9f) * sky_red && rgb[0] < 1.1f * sky_red,
              std::string("the sky ") + what);
      }
    }
    // A load, under the same sun into a place with another sky, and into a room.
    for (const bool open : {true, false}) {
      float rgb[3]{}, guidance[4]{};
      uint32_t updates = 0;
      bool room = false;
      level.forget = true;
      measure({"another place", open ? 1000.0f : 67.0f, 70000, true, 1, 1}, rgb, guidance, &room, &updates, 16, open);
      level.forget = false;
      std::printf("The sky after a load, %s: %.4g %.4g %.4g nits, %u fits, the room %.4g nits\n",
                  open ? "outside" : "in a room", rgb[0], rgb[1], rgb[2], updates, guidance[0]);
      check(open ? !room && updates > 0 && near_to(rgb[0], 1370) : room && updates == 0 && near_to(rgb[0], 4200),
            "the sky of the place before a load");
      check(near_to(guidance[0], open ? 1000.0f : 67.0f), "the room of the place before a load");
    }
    // The game started in a room by day: a clear sky for that sun. By a night with no sun drawn the room's own.
    gi::Shutdown();
    if (!gi::Initialize(gpu.device, &why)) {
      check(false, "GI calibration setup: " + why);
      return;
    }
    bool day_known = false;  // (once a sun has been drawn, its sky stays where a view draws none)
    for (const auto& [grid, by_day] : {std::pair{true, false}, std::pair{false, false}, std::pair{true, true},
                                       std::pair{false, true}, std::pair{true, false}}) {
      day_known |= by_day;
      float rgb[3]{}, guidance[4]{};
      uint32_t updates = 0;
      bool room = false;
      measure({"a first room", 67, by_day ? 70000.0f : 0.0f, grid, 1, 1}, rgb, guidance, &room, &updates, 16);
      std::printf("The sky before one is seen, a grid %d, a sun %d: %.4g %.4g %.4g nits\n", grid, by_day, rgb[0],
                  rgb[1], rgb[2]);
      check(room && updates == 0, "a room's light taken for a sky seen");
      check(day_known ? near_to(rgb[0], 4200) && near_to(rgb[2], 7350) : rgb[1] > 60 && rgb[1] < 85,
            "the sky before one is seen");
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
  sun.fills_cast = true;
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
  // The bounced light a surface shows: ours, and what the mark over it asks for of the artists' (fill_mark.h; the bake
  // here is grey, and stored as it is shown).
  const auto theirs_at = [](const std::vector<uint8_t>& data, size_t i) {
    uint16_t word;
    std::memcpy(&word, data.data() + 8 * i + 6, 2);
    return fill_mark::ReadMark(word).light;
  };
  const auto shown_at = [&](const std::vector<uint8_t>& data, size_t i, size_t j) {
    return half_at(data, i, j) + theirs_at(data, i);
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
  // By the bake at each place, all round the wall: a cave's, which lets twice its 0.1 nit in of the sky's 4, and a
  // room's, open to the day. (2.9 of the 4 get to a wall under the open sky. Each ray is held by what comes from its
  // own side, and from the sides of a half open one less does: up to a quarter more than twice in all.) And without its
  // word.
  constexpr float kCaveDay = 0.2f / 2.9f;
  const auto make_grid = [&](float nits, const std::vector<float>& words) {
    auto made = MakeBakeGrid(4000, bake_grid::kDayMore, bake_grid::kDayShut, 10 * bake_grid::kDayShut,
                             [&](uint32_t, const float*, float to[6]) {
                               for (int i = 0; i < 6; ++i) to[i] = nits;
                             });
    std::memcpy(made.data(), words.data(), words.size() * sizeof(float));
    return UploadSky(gpu, made);
  };
  // And the artists' light under ours, as far as the place lacks light: in the cave our rays bring as much as it has,
  // and in the open next to nothing of the 1000 nits.
  enum Bake : uint8_t { kNoWord, kCave, kOpenPlace, kBakes };
  constexpr float kUnder = bake_grid::kFill;
  // How open the wall is with the sheet 30 cm before it, by rays that count from 1 m on as open, a ray by its cosine to
  // the wall: h^2 + 2 h (1 - h). They start some 3.3 cm off it (2, and 2 in 1000 of the distance to it), so h = 0.267;
  // from skin, eyes and hair 0.4 cm (surface_rays.hlsli, FromCloseBy), so 0.296.
  constexpr float kOpenBehind = 0.46f, kOpenBehindBodies = 0.505f;
  ComPtr<ID3D12Resource> levels[kBakes][2];  // [the artists' light under ours]
  for (int under = 0; under < 2; ++under) {
    const auto words = level_words(under ? kUnder : 0);
    levels[kNoWord][under].Attach(make_level(words));
    levels[kCave][under].Attach(make_grid(0.1f, words));
    levels[kOpenPlace][under].Attach(make_grid(1000, words));
    for (const auto& level : levels) {
      if (level[under]) continue;
      check(false, "the bake's grids");
      return;
    }
  }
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
    Bake bake_before = kBakes;  // (none: the first run's light too is there at once)
    enum class EffectTest { kMirror, kBounce, kPath, kSeparate, kJoint, kMixed };
    struct Run {
      EffectTest effect;
      float level = 1.0f;   // the player's lift of the bounced light
      Bake bake = kNoWord;  // by which grid
      bool under = false;   // the artists' light under ours, where the place lacks light
    };
    for (const Run& run :
         {Run{EffectTest::kMirror}, Run{EffectTest::kBounce}, Run{EffectTest::kPath}, Run{EffectTest::kSeparate},
          Run{EffectTest::kJoint}, Run{EffectTest::kMixed}, Run{EffectTest::kBounce}, Run{EffectTest::kPath},
          Run{EffectTest::kMirror}, Run{EffectTest::kJoint, 2.0f}, Run{EffectTest::kPath, 1, kCave},
          Run{EffectTest::kPath, 1, kOpenPlace}, Run{EffectTest::kSeparate, 1, kCave},
          Run{EffectTest::kJoint, 1, kCave}, Run{EffectTest::kPath, 1, kCave, true},
          Run{EffectTest::kPath, 1, kOpenPlace, true}, Run{EffectTest::kSeparate, 1, kOpenPlace, true},
          Run{EffectTest::kJoint, 2.0f, kOpenPlace, true}, Run{EffectTest::kPath}}) {
      const auto effect = run.effect;
      const float day = run.bake == kCave ? kCaveDay : 1;  // what the bake there lets through of the sky
      const double under = run.under && run.bake == kOpenPlace ? kUnder : 0;
      settings.bounced_level = run.level;
      in.sky_level = levels[run.bake][run.under]->GetGPUVirtualAddress();
      if (run.bake != bake_before) {
        // Another light, all of it at once: the camera far away for a round of the probes, and back.
        bake_before = run.bake;
        const float elsewhere[3] = {1e6f, 0, 0};
        in.fit = fit->GetGPUVirtualAddress();
        in.tlas = scenes.clear;
        for (uint32_t i = 0; i < 3 * settings.periods[0]; ++i, ++frame) {
          in.frame = frame;
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->SetDescriptorHeaps(1, heap.GetAddressOf());
            probes::RecordBegin(list);
            probes::RecordUpdate(list, in, i < settings.periods[0] ? elsewhere : camera, frame, settings);
            probes::RecordBounceCache(list, in, i == 0);
            probes::RecordEnd(list);
          });
        }
      }
      const bool path = effect == EffectTest::kPath, gi_on = effect != EffectTest::kMirror,
                 spec = effect != EffectTest::kBounce;
      const bool joint = effect == EffectTest::kJoint || effect == EffectTest::kMixed;
      for (unsigned phase = 0; phase < 4; ++phase) {
        const bool valid = phase != 2, occluded = phase == 1, quality = phase == 1 || phase == 3;
        in.fit = sun.fit = (valid ? fit : wrong)->GetGPUVirtualAddress();
        in.tlas = sun.tlas = occluded ? scenes.blocked : scenes.clear;
        if (!moving && phase % 2 == 1) probes::SceneGrew();  // (the add-on's word that the environment is another)
        sun.no_glossy_ris = !quality;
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
                                               0, true, quality ? 2 : 1, 0, k, mode),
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
            const auto entries = gpu.Read(probes::ListBuffer(), 4 * n, probes::GlowSeenAt() + FF7RT_GLOW_SEEN_BYTES);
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
          double reflected = 0, light = 0, unlit = 0;  // (unlit: the light where the bake is black)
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
            const float level = shown_at(d, i, 0) * 0.2126f + shown_at(d, i, 1) * 0.7152f + shown_at(d, i, 2) * 0.0722f;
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
                !hair_traced || run.under ||
                (occluded ? strands < 0.7 * run.level * day : strands > 0.7 * falls && strands < 1.3 * falls);
            if (!mirrored) std::printf("  phase %u, frame %u: %.4f, %.4f\n", phase, k, strands, falls);
            check(mirrored, "hair does not mirror the light before it");
          }
          // What is shown is what the rays find: the open sky's light with nothing before the wall (4, and half of it
          // from below the horizon), also where the bake is black, and hardly any with the sheet there. And where the
          // artists' light lies under it, over that a share of the bake's 2, less than half of it behind the sheet.
          if (gi_on && valid && k >= 9) {
            if (k == 9 && phase < 2)
              std::printf(
                  "The player's light (%s) x%.0f, the day x%.2f, %.2f of it the artists', effect %d, %s: %.3f, and "
                  "%.3f where the bake is black\n",
                  moving ? "moving" : "static", run.level, day, under, static_cast<int>(effect),
                  occluded ? "blocked" : "clear", light, unlit);
            const double ours = run.level * day;
            const double artists = under * run.level * 2 * 15 / 16 * (occluded && !moving ? kOpenBehind : 1);
            const double least = occluded ? 0 : 2.4 * ours, most = (occluded ? 1.2 : day < 1 ? 3.8 : 3.2) * ours;
            // (Where the bake is black the picture has the game's light too: none. It is a narrow strip, by few rays.)
            const bool ok = light >= least + 0.9 * artists && light < most + 1.1 * artists && unlit < 1.2 * most &&
                            (occluded || unlit > 2.2 * ours);
            if (!ok) std::printf("  phase %u, frame %u: %.3f, %.3f\n", phase, k, light, unlit);
            check(ok, "light at another level than the rays' and the artists' share");
          }
          // The polish faces the sky in the clear scene. A hit replaces the
          // capture with light from the blocker. Test both directions after
          // the samples have settled, including the actor behind a moving wall.
          if (spec && valid && k >= 9) {
            const double mean = reflected / (n / 2);
            if (occluded && day < 1 && k == 11)
              std::printf("  reflected off the blocker by day x%.3g, effect %d: %.4f\n", day, static_cast<int>(effect),
                          mean);
            check(occluded ? mean > 0.12 * day : mean < 0.02, "reflection did not follow the blocker");
          }
          if (path && valid) {
            check(occluded ? sunlit <= n / 100 : sunlit >= n * .75, "direct sun did not follow the blocker");
            check(occluded ? fixture <= n / 100 : fixture >= n / 4, "lamp did not follow the blocker");
            // (Scenery and props never stop it; characters do: direct_history.hpp.)
            check(filled >= n / 4, "a broad fill stopped by the set");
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
      auto reflect = reflections::RrForm({});
      reflect.shared_sample = reflect.velocity = reflect.smooth_one_hit = true;
      reflect.held = path || k == 0;
      reflect.rough_one_hit = reflect.rougher_one_hit = true;
      reflect.character_rays = 2;
      reflect.character_reach = 3;
      const auto shared = reflections::Buffer()->GetGPUVirtualAddress();
      check(path
                ? probes::RecordPathIndirect(list, in, 2, shared, true, false, 0, true, 1, 0, k,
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

  // A broad reflection from the same four rays as the diffuse light. On the rough strip of a wall
  // facing open sky, check the mean and variance of the weight passed to the game's reflection captures.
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
        const double sky_weight = half_at((j == 0 ? first : multi).reflection, i, 3) - 2;
        sums[j] += sky_weight;
        squares[j] += sky_weight * sky_weight;
      }
    }
    const auto variance = [&](int j) { return squares[j] / count - std::pow(sums[j] / count, 2); };
    std::printf(
        "Rough reflections, %zu pixels, sky weight from one ray %.4f, from four %.4f, variance %.4f -> %.4f, "
        "%zu diffuse changes\n",
        count, sums[0] / count, sums[1] / count, variance(0), variance(1), indirect_changes);
    check(indirect_changes == 0, "reusing diffuse rays changed the diffuse light");
    check(sums[0] > 0 && std::abs(sums[1] / sums[0] - 1) < 0.05, "rough reflections changed the sky's mean weight");
    check(variance(0) > 0 && variance(1) < 0.45 * variance(0), "rough reflections still use one ray of four");
  }

  // The artists' light under ours, where the place has next to none of its own for what they have there: the probes ask
  // under a grid of kBright nits. (The pictures then have one near what the screen reflects.) As much of it
  // as they have: the bake's 2, as far as a surface is open near by (kOpenBehind), a quarter of
  // it on the marked surfaces where the shot leaves them a quarter; none where the bake is black. The least a room has
  // of it: that share, over ours whole, at each pixel. Of a reflection, the same as far as the surface is no mirror (or
  // has no rays of its own for it), and of the game's part the captures by the square of what its screen-space one
  // leaves open. And none at all where the bake has no word of the place.
  {
    constexpr float kLeft = 0.25f, kBright = 2e6f;
    const float near_nits = 2 / in.pre_exposure;
    ComPtr<ID3D12Resource> bright, alone, under, none, unknown;
    bright.Attach(make_grid(kBright, level_words(kUnder)));
    alone.Attach(make_grid(near_nits, level_words(1, 0, 0, kLeft)));
    under.Attach(make_grid(near_nits, level_words(kUnder, 0, 0, kLeft)));
    none.Attach(make_grid(near_nits, level_words(0, 0, 0, kLeft)));
    unknown.Attach(make_level(level_words(1, 0, 0, kLeft)));
    // (What a place lacks is the probes' word: all of them have to have been asked under the level.)
    const auto measured_by = [&](ID3D12Resource* level) {
      in.sky_level = level->GetGPUVirtualAddress();
      update(2 * *std::max_element(std::begin(settings.periods), std::end(settings.periods)));
    };
    measured_by(unknown.Get());
    {
      const Picture shown = picture(true, unknown.Get(), false, 0);
      double most = 0;
      for (size_t i = 0; i < n; ++i) most = std::max(most, static_cast<double>(theirs_at(shown.diffuse, i)));
      check(most == 0, "the artists' light in a place that the bake has no word of");
    }
    measured_by(bright.Get());
    const auto step = [](float edge) {
      const float t = std::clamp((edge - 0.10f) / 0.52f, 0.0f, 1.0f);
      return t * t * (3 - 2 * t);
    };
    for (const bool path : {true, false}) {
      for (const bool marked : {false, true}) {
        double all[2] = {}, counts[2] = {}, hair = 0, most_black = 0;  // [bodies, not their hair]
        double mirrored = 0, mirrored_right = 0;
        size_t off = 0, glossy_off = 0;
        for (uint32_t k = 0; k < 4; ++k) {
          const Picture ours = picture(path, none.Get(), marked, k), theirs = picture(path, alone.Get(), marked, k),
                        both = picture(path, under.Get(), marked, k);
          for (size_t i = 0; i < n; ++i) {
            const size_t x = i % width;
            const float shown = theirs_at(theirs.diffuse, i);
            if (x < width / 16) {
              most_black = std::max(most_black, static_cast<double>(shown));
            } else if (x >= 7 * width / 8) {
              hair += shown * 8.0 / (4.0 * static_cast<double>(n));
            } else {
              all[skin_or_hair(x)] += shown;
              ++counts[skin_or_hair(x)];
            }
            for (int j = 0; j < 3; ++j) {
              // (Where the bake is black there is the artists' light too: none. A mark has steps of 3%.)
              const float share = shown * kUnder, right = shown_at(ours.diffuse, i, j) + share;
              off += std::fabs(shown_at(both.diffuse, i, j) - right) > 0.003f * right + 0.03f * share + 1e-4f;
            }
            if (!path && x >= 7 * width / 8) continue;
            const float rough = static_cast<float>(b[4 * i + 2]) / 255 * (b[4 * i + 3] == 3 ? 0.93655f : 1);
            // (Path tracing's rough surfaces reflect what their diffuse rays find: they have the whole share here.)
            const float broad = x >= 7 * width / 8 || (path && rough >= 0.35f) ? 1 : step(rough);
            const float share = broad * kUnder, captures = 0.75f * 0.75f;
            // (As far as it is a mirror it shows the grey sheet as the eye sees it there: with as much of their light
            // over ours as the shot leaves on a thing with the mark. fill_light.hlsli, SeenLight. None in a frame that
            // has no ray for the pixel; and a ray counts for more or less than their mean, so a pixel has some slack.)
            const float sheet = half_at(ours.reflection, i, 0) > 0 ? (1 - broad) * 0.35f * 2 * kLeft * kUnder : 0;
            for (int j = 0; j < 4; ++j) {
              const float game_part = j == 3 ? captures : 0.5f * (1 - captures);
              const float was = half_at(ours.reflection, i, j) - (j == 3 ? 2.0f : 0.0f);
              const float now = half_at(both.reflection, i, j) - (j == 3 ? 2.0f : 0.0f);
              const float part = j == 3 ? 0 : sheet, right = game_part * share + was + part;
              glossy_off += std::fabs(now - right) > 0.004f * right + 2e-3f + 0.7f * part;
              if (part > 0) mirrored += now - was - game_part * share, mirrored_right += part;
            }
          }
        }
        for (int body = 0; body < 2; ++body) all[body] /= std::max(counts[body], 1.0);
        std::printf(
            "All of the artists' light, %s, %s: %.3f on the wall, %.3f on skin and eyes, %.3f on hair, at most %.3f "
            "where the bake is black; the least a room has of it, %zu and %zu values wrong, a mirror's x%.3f\n",
            path ? "path tracing" : "ray tracing", marked ? "marked" : "unmarked", all[0], all[1], hair, most_black,
            off, glossy_off, mirrored / mirrored_right);
        const double right = 2 * kOpenBehind * (marked ? kLeft : 1.0f),
                     of_bodies = right * kOpenBehindBodies / kOpenBehind;
        check(std::abs(all[0] / right - 1) < 0.04 && std::abs(all[1] / of_bodies - 1) < 0.04,
              "the artists' light is not the bake's as far as a surface is open");
        check(hair > 0.5 * right && hair < 2 * right, "the artists' light on hair");
        check(most_black == 0, "the artists' light where they have none");
        check(off < n / 200, "the light shown is not ours and the artists' share of theirs");
        check(glossy_off < n / 200, "a reflection is not ours and the artists' share of theirs");
        check(std::abs(mirrored / mirrored_right - 1) < 0.03, "what a mirror shows of the artists' light on a thing");
      }
    }
    // Where the bake has the place far darker or far brighter than what the screen reflects there: the game's part as
    // its mean of logarithms has it with captures as bright as the bake (reflections.hlsl, GameReflection).
    for (const float nits : {0.1f, 1000.0f}) {
      // (No update of the probes in between: the place lacks light as before.)
      ComPtr<ID3D12Resource> without, share;
      without.Attach(make_grid(nits, level_words(0)));
      share.Attach(make_grid(nits, level_words(kUnder)));
      const Picture ours = picture(true, without.Get(), false, 0), both = picture(true, share.Get(), false, 0);
      const float over = std::log2(0.5f / (nits * in.pre_exposure)), open = 0.75f;
      const float screen = 0.5f * (1 - open * open) * std::exp2(-open * std::max(over, 0.0f)),
                  captures = open * open * std::exp2((1 - open) * std::min(over + 5, 0.0f));
      size_t values = 0, off = 0;
      double parts[2] = {};
      for (size_t i = 0; i < n; ++i) {
        const size_t x = i % width;
        if (x < width / 2 || skin_or_hair(x)) continue;  // (the rough ones: no mirror's light in theirs)
        for (int j = 0; j < 4; ++j) {
          const float marker = j == 3 ? 2.0f : 0.0f;
          const float was = half_at(ours.reflection, i, j) - marker, now = half_at(both.reflection, i, j) - marker;
          const float right = was + (j == 3 ? captures : screen) * kUnder;
          off += std::fabs(now - right) > 0.05f * right + 2e-3f;
          parts[j == 3] += (now - was) / kUnder / (j == 3 ? 1.0 : 3.0);
          ++values;
        }
      }
      const double pixels = std::max(static_cast<double>(values) / 4, 1.0);
      std::printf(
          "The game's reflection at %g nits by the bake: %.3f of the screen's 0.5, %.3f of its captures (%.3f, %.3f); "
          "%zu of %zu values wrong\n",
          nits, parts[0] / pixels, parts[1] / pixels, screen, captures, off, values);
      check(values > n && off < values / 100, "the game's reflection where the screen and the bake differ");
    }
    measured_by(sky.Get());
  }

  // A low sun shines in between the wall and the sheet, onto the sheet. The wall's polish mirrors it, and skin, eyes
  // and hair on the wall get light off it. Where the artists take half of the sun off their cast, or all of it
  // (SunOnMoving; no point of the sheet is in view here: tests/sun_on_cast.hpp), both lose that much: the polish as one
  // of the scenery's surfaces, the body where it has the mark itself. A body without it loses nothing.
  //   Where they take it off everything within a region (the Mythril Mine's: bake_light.hlsli, SunWithin), all of these
  // lose that much, but for a place in the open, whose sun is whole; and without the bake's word none is taken for one.
  for (const bool path : {true, false}) {
    using Sums = std::pair<double, double>;  // the polish's light, the bodies'
    const auto sums = [&](ID3D12Resource* level, bool marked) {
      Sums s = {};
      for (uint32_t k = 0; k < 4; ++k) {
        const Picture seen = picture(path, level, marked, k);
        for (size_t i = 0; i < n; ++i) {
          const size_t x = i % width;
          if (x < width / 2) s.first += half_at(seen.reflection, i, 1);
          if (skin_or_hair(x)) s.second += half_at(seen.diffuse, i, 1);
        }
      }
      return s;
    };
    const auto with = [&](const std::vector<float>& words, bool marked) {
      ComPtr<ID3D12Resource> level;
      level.Attach(make_level(words));
      return sums(level.Get(), marked);
    };
    double polish[2][3] = {}, body[2][3] = {};  // [the picture's surfaces marked][none, half, all of the sun taken]
    for (int marked = 0; marked < 2; ++marked)
      for (int halves = 0; halves < 3; ++halves)
        std::tie(polish[marked][halves], body[marked][halves]) =
            with(level_words(0, 0.5f * static_cast<float>(halves)), marked != 0);
    // The sun's part of each: what of it is left, where none and where half of it is taken.
    const double off_polish = polish[1][0] - polish[1][2], off_body = body[1][0] - body[1][2];
    const auto left = [](const double (&light)[3], double whole, double none, int halves) {
      return (light[halves] - none) / whole;
    };
    std::printf(
        "The cast's sun, %s: the polish %.3f of its light by it, half of it %.3f, unmarked %.3f; bodies %.3f, "
        "%.3f, unmarked %.3f and %.3f\n",
        path ? "path tracing" : "ray tracing", off_polish / polish[1][0], left(polish[1], off_polish, polish[1][2], 1),
        left(polish[0], off_polish, polish[1][2], 1), off_body / body[1][0], left(body[1], off_body, body[1][2], 1),
        left(body[0], off_body, body[1][2], 1), left(body[0], off_body, body[1][2], 2));
    check(off_polish > 0.5 * polish[1][0] && off_body > 0.3 * body[1][0], "the low sun does not reach the thing");
    for (const auto& surfaces : polish)
      check(std::abs(left(surfaces, off_polish, polish[1][2], 0) - 1) < 0.01 &&
                std::abs(left(surfaces, off_polish, polish[1][2], 1) - 0.5) < 0.01 &&
                std::abs(left(surfaces, off_polish, polish[1][2], 2)) < 0.01,
            "a mirror shows the cast in another sun than the picture");
    check(std::abs(left(body[1], off_body, body[1][2], 1) - 0.5) < 0.01, "a marked body gets its light by another sun");
    for (int halves = 0; halves < 3; ++halves)
      check(std::abs(left(body[0], off_body, body[1][2], halves) - 1) < 0.01,
            "a body without the mark loses the sun that its cast loses");
    // The region's. (A cave holds the day back anyhow: there by the little sun that gets in.)
    const auto part = [&](const Sums& light, const Sums& none) {
      return Sums{(light.first - none.first) / off_polish, (light.second - none.second) / off_body};
    };
    const Sums none = {polish[1][2], body[1][2]};
    const Sums taken = part(with(level_words(0, 0, 0.5f), false), none),
               all = part(with(level_words(0, 0, 1), false), none);
    ComPtr<ID3D12Resource> open_place, cave, cave_no_sun, cave_sun;
    open_place.Attach(make_grid(1000, level_words(0, 0, 1)));
    cave.Attach(make_grid(0.1f, level_words(0, 0, 1)));
    cave_no_sun.Attach(make_grid(0.1f, level_words(0, 1, 1)));
    cave_sun.Attach(make_grid(0.1f, level_words(0)));
    const Sums in_open = part(sums(open_place.Get(), false), none);
    const Sums sunless = sums(cave_no_sun.Get(), true), sunlit = sums(cave_sun.Get(), false),
               region = sums(cave.Get(), false);
    const Sums within = {(region.first - sunless.first) / (sunlit.first - sunless.first),
                         (region.second - sunless.second) / (sunlit.second - sunless.second)};
    std::printf(
        "The region's sun, %s: half taken %.3f and %.3f, all %.3f and %.3f, in the open %.3f and %.3f, in a cave %.3f "
        "and %.3f (its light with the sun %.3g and %.3g times that without)\n",
        path ? "path tracing" : "ray tracing", taken.first, taken.second, all.first, all.second, in_open.first,
        in_open.second, within.first, within.second, sunlit.first / sunless.first, sunlit.second / sunless.second);
    for (const auto& [got, right] :
         {std::pair{taken, 0.5}, std::pair{all, 0.0}, std::pair{in_open, 1.0}, std::pair{within, 0.0}})
      check(std::abs(got.first - right) < 0.02 && std::abs(got.second - right) < 0.02, "the region's sun");
    check(sunlit.first > 1.01 * sunless.first && sunlit.second > 1.2 * sunless.second,
          "no sun gets into the cave: no test");
  }
  own_rays.reset();

  // Our copy of the wall a little before the drawn one, as while the game streams its finer meshes in: the drawn wall
  // is lit as it is with ours in its place, by the lifts the pass finds there (src/ray_lift.hlsl), and by next to
  // nothing without them. (Hair is left alone: it is never the environment's.)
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
    enum Part { kSun, kLamp, kFillLight, kBounced, kSky, kParts };
    constexpr const char* kNames[kParts] = {"the sun", "a lamp", "a fill light", "bounced light", "the polish's sky"};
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
          if (x < width / 2) sum.parts[kSky] += half_at(seen.reflection, i, 3) - 2;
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
        // (Nothing but a character stops a fill light.)
        check(part == kFillLight ? std::abs(without - 1) < 0.03 : without < 0.1,
              std::string("an older copy of a wall that is no test: ") + kNames[part]);
      }
      std::printf("\n");
    }
  }
}

}  // namespace ff7rt::test
