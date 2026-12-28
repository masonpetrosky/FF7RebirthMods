// The scene stage 5's offline tests share (tests/gi_test.cpp, tests/probes_test.cpp): Kalm's (tests/kalm_scene.hpp)
// with stage 4's albedo captured and a check's TLAS (the characters and props in it); the game's composite and
// SampleGI of the same frame (their dumps, tests/dispatch_harness.hpp); the sun's DeferredLightUniforms; our heap of
// the scene depth and SampleGI's own G-buffers A and B (the sun's draw's differ from them on a few distant texels: a
// replay's noise); and `in`, the gi::LightInputs of our passes' tests' form (those heap slots, the scene's buffers,
// the View, the sun, PreExposure, our sky's buffer, the verdict on the scene's fit (scene_fit.hpp, made here), the
// view rect).
// Open takes the tests' first ten arguments: <survey reference> <depth folder> <View cbuffer> <draws reference>
// <G-buffer A raw> <G-buffer B raw> <composite manifest> <SampleGI manifest> <sun's DeferredLightUniforms>
// <dxc folder>.
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "bake_grid.hpp"
#include "common/dxc.hpp"
#include "composite_bakes.hpp"
#include "dispatch_harness.hpp"
#include "gi.hpp"
#include "kalm_scene.hpp"
#include "scene_fit.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace ff7rt::test {

class GiScene {
 public:
  KalmScene kalm;
  ff7r::Dxc dxc;
  DispatchHarness composite, sample;
  std::vector<uint8_t> gbuffer_a_raw;
  ID3D12Resource* gbuffer_a = nullptr;
  ID3D12Resource* gbuffer_b = nullptr;
  // The scene depth (0), G-buffers A (1) and B (2), motion vectors (3, SetVelocity).
  ID3D12DescriptorHeap* heap = nullptr;
  capture::CheckResult traced;  // the check whose TLAS our rays trace
  float pre_exposure = 0;       // the composite's View_PreExposure
  float ambient_left = 1;       // and what the shot leaves of the artists' ambient light on what is marked for it
  float sun_rows[28] = {};      // the sun's DeferredLightUniforms
  gi::LightInputs in;
  uint32_t width = 0, height = 0;
  size_t pixels = 0;
  // Set before Open: the frame's other environment chains (KalmScene::more_surveys, tools/export_chains_f8775.sh), so
  // that the scene holds the whole view; their materials' albedo and a masked chain's masks are captured too.
  std::vector<std::string> more_surveys;
  // Set before Open: the shadow passes' draws reference (tools/dump_shadow_draws_f8760.sh), drawn in every frame as
  // the game's shadow passes draw them, so that the TLAS holds what the game's does (its casters out of view too).
  std::string shadow_draws;
  // Set before Open (session 112, "A place first seen"): 1 every material tile its texels' average (--albedo-flat: no
  // texture within a material, each its own mean), 2 no tile (--albedo-grey: every environment material the neutral
  // grey, as before its capture).
  uint32_t albedo_form = 0;
  ID3D12Resource* flat_tiles = nullptr;  // albedo_form 1's tiles

  GiScene() = default;
  GiScene(const GiScene&) = delete;
  GiScene& operator=(const GiScene&) = delete;
  ~GiScene() {
    for (IUnknown* p : {static_cast<IUnknown*>(gbuffer_a), static_cast<IUnknown*>(gbuffer_b),
                        static_cast<IUnknown*>(heap), static_cast<IUnknown*>(flat_tiles)})
      if (p != nullptr) p->Release();
  }

  // Slot 3: `velocity` (R16G16_UNORM, the game's motion vectors' form; the caller keeps it) as the motion vectors.
  void SetVelocity(ID3D12Resource* velocity) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T{3} * increment_;
    kalm.gpu.device->CreateShaderResourceView(velocity, nullptr, h);
  }

  // Slot 4: UAV texture (e.g., pre-lamp SceneColor R16G16B16A16_FLOAT for RecordBounceEmissive).
  void SetEmissiveUav(ID3D12Resource* tex) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T{4} * increment_;
    kalm.gpu.device->CreateUnorderedAccessView(tex, nullptr, nullptr, h);
  }

  // The GPU handle of the heap's slot `i`.
  D3D12_GPU_DESCRIPTOR_HANDLE Slot(UINT i) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64{i} * increment_;
    return h;
  }

  // A material tile's bytes (survey.hpp kAlbedoTileBytes: 64 x 64 texels, base colour sRGB-encoded, metallic on top).
  static constexpr size_t kTileTexels = 64 * 64, kTileBytes = kTileTexels * 4;

  // Every tile of `tiles` its texels' average: the base colour averaged in linear and encoded back, metallic as is.
  static void FlattenTiles(std::vector<uint8_t>& tiles) {
    const auto linear = [](double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    const auto srgb = [](double l) { return l <= 0.0031308 ? l * 12.92 : 1.055 * std::pow(l, 1 / 2.4) - 0.055; };
    for (size_t t = 0; t + kTileBytes <= tiles.size(); t += kTileBytes) {
      double sum[4] = {};
      for (size_t i = 0; i < kTileTexels; ++i) {
        uint32_t v = 0;
        memcpy(&v, &tiles[t + i * 4], 4);
        for (int k = 0; k < 3; ++k) sum[k] += linear(((v >> (8 * k)) & 255u) / 255.0);
        sum[3] += (v >> 24) / 255.0;
      }
      uint32_t flat = 0;
      for (int k = 0; k < 4; ++k) {
        const double mean = sum[k] / kTileTexels, coded = k < 3 ? srgb(mean) : mean;
        flat |= static_cast<uint32_t>(std::lround(std::clamp(coded, 0.0, 1.0) * 255.0)) << (8 * k);
      }
      for (size_t i = 0; i < kTileTexels; ++i) memcpy(&tiles[t + i * 4], &flat, 4);
    }
  }

  // 0 when set up; else the test's exit code (2: missing inputs, 1: a check failed), the reason printed.
  int Open(char* const* paths, bool gbv) {
    std::string error;
    kalm.more_surveys = more_surveys;
    if (!kalm.Open(paths[0], paths[1], paths[2], paths[3], gbv, &error, shadow_draws)) {
      std::printf("%s\n", error.c_str());
      return 2;
    }
    Gpu& gpu = kalm.gpu;
    capture::Manager& manager = kalm.manager;
    FakeFrames& frames = kalm.frames();
    width = kalm.width;
    height = kalm.height;
    pixels = size_t{width} * height;
    gbuffer_a_raw = ReadFile(paths[4]);
    gbuffer_a = PixelTexture(gpu, gbuffer_a_raw, width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
    gbuffer_b = PixelTexture(gpu, ReadFile(paths[5]), width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
    const std::vector<uint8_t> sun = ReadFile(paths[8]);
    if (gbuffer_a == nullptr || gbuffer_b == nullptr || sun.size() < 112 || gbuffer_a_raw.size() < pixels * 4) {
      std::printf("missing inputs\n");
      return 2;
    }
    gbuffer_a->SetName(L"gi scene G-buffer A");  // named for GPU-based validation's messages
    gbuffer_b->SetName(L"gi scene G-buffer B");
    // Stage 4's albedo: the materials the base pass's batch draws captured (tests/albedo_test.cpp), the masked chains'
    // masks (KalmScene::CaptureMasks), then a check with the characters and props and every mask in: our rays trace
    // its TLAS, before any more frames run.
    size_t drawn = KalmScene::CountLines(std::filesystem::path(paths[0]) / "albedo" / "expected.txt", "material");
    if (drawn == 0) {
      std::printf("the fake game has no albedo capture (its \"albedo\" folder)\n");
      return 2;
    }
    for (const std::string& more : more_surveys)
      drawn += KalmScene::CountLines(std::filesystem::path(more) / "albedo" / "expected.txt", "material");
    frames.RunUntil([&]() { return manager.stats().albedo_tiles + manager.stats().albedo_none >= drawn; },
                    more_surveys.empty() ? 100 : 400, "the materials' albedo captured");
    const size_t masks = kalm.CaptureMasks();
    if (masks == 0)
      for (int i = 0; i < 5; ++i) frames.Run();  // the records written at a close after the round's readback
    {
      const capture::Manager::Stats st = manager.stats();
      std::printf(
          "the capture: %llu BLASes built (%llu triangles), copies done %llu, decodes done %llu, cuts done %llu; "
          "no room %llu, out of range %llu, sizes differ %llu, no status %llu; meshes finer %llu, coarser %llu, "
          "unexpected %llu; groups new %llu, dropped %llu\n",
          static_cast<unsigned long long>(st.blas_built), static_cast<unsigned long long>(st.blas_triangles),
          static_cast<unsigned long long>(st.copies_done), static_cast<unsigned long long>(st.decodes_done),
          static_cast<unsigned long long>(st.cuts_done), static_cast<unsigned long long>(st.no_room),
          static_cast<unsigned long long>(st.out_of_range), static_cast<unsigned long long>(st.sizes_differ),
          static_cast<unsigned long long>(st.no_status), static_cast<unsigned long long>(st.meshes_finer),
          static_cast<unsigned long long>(st.meshes_coarser), static_cast<unsigned long long>(st.meshes_unexpected),
          static_cast<unsigned long long>(st.groups_new), static_cast<unsigned long long>(st.groups_dropped));
    }
    if (!more_surveys.empty())
      std::printf(
          "the whole view: %zu more chains, %zu materials' albedo (%llu tiles, %llu none), %zu masks (%llu "
          "masked)\n",
          more_surveys.size(), drawn, static_cast<unsigned long long>(manager.stats().albedo_tiles),
          static_cast<unsigned long long>(manager.stats().albedo_none), masks,
          static_cast<unsigned long long>(manager.stats().masks_masked));
    if (!shadow_draws.empty()) frames.shadow_draws = &kalm.shadow_draws;
    // (Rounds enough for the characters' clothes to be parted into whole and torn triangles, as they are in play:
    // capture_internal.hpp, CutOutSection.)
    kalm.CheckWithDraws(28, true);
    {
      const capture::Manager::Stats st = manager.stats();
      std::printf("clothes: parted into whole and torn triangles %llu times, solid %llu times, masked %llu times\n",
                  static_cast<unsigned long long>(st.draws_split), static_cast<unsigned long long>(st.draws_whole),
                  static_cast<unsigned long long>(st.draws_masked));
    }
    if (frames.checks.empty()) {
      std::printf("no check\n");
      return 1;
    }
    traced = frames.checks.back();
    const KalmScene::DrawInstanceCounts placed = kalm.CountDrawInstances(traced);
    std::printf(
        "the scene: %u environment instances, %u character and prop instances (in the TLAS %u: %u of them "
        "where another of the same BLAS stands, %u more placed exactly as another BLAS is); albedo tiles %u\n",
        traced.instances, traced.draw_instances, placed.active, placed.stacked, placed.alike, manager.albedo_tiles());
    {
      // What building a scene costs on the GPU (its environment's and draws' instances gathered, its TLAS built), the
      // log's "scenes at the light draws" offline: build 51's gather took it from 0.22 to 0.36 ms a present in game.
      const capture::Manager::Stats st = manager.stats();
      const uint64_t ns = st.gpu_ns[capture::Manager::kScene] + st.gpu_ns[capture::Manager::kTlas];
      std::printf(
          "the scenes' GPU time: %.3f ms a scene; the gather's copies left out in the last scene read back %u "
          "(the log's count)\n",
          ns / 1e6 / std::max<uint64_t>(st.scene_tlases, 1), manager.last_scene_copies());
    }
    // The game's composite and SampleGI of the same frame.
    const std::filesystem::path dirs[] = {paths[9]};
    if (!dxc.Initialize(dirs, 1, &error) || !composite.Load(gpu, paths[6], &error) ||
        !sample.Load(gpu, paths[7], &error, false, bake_grid::kMostEnvironments)) {
      std::printf("%s\n", error.c_str());
      return 2;
    }
    if (!gi::Initialize(gpu.device, &error) || !bake_grid::Initialize(gpu.device, &error) ||
        !scene_fit::Initialize(gpu.device, &error)) {
      std::printf("our passes: %s\n", error.c_str());
      return 2;
    }
    // The composite's View: PreExposure (+2628).
    const std::vector<uint8_t> composite_view =
        ReadFile(std::filesystem::path(paths[6]).parent_path() / "cb_Compute_View.bin");
    if (composite_view.size() >= 2632) memcpy(&pre_exposure, composite_view.data() + 2628, 4);
    if (composite_view.size() >= FF7RT_VIEW_AMBIENT_MODIFIER + 4)
      memcpy(&ambient_left, composite_view.data() + FF7RT_VIEW_AMBIENT_MODIFIER, 4);
    memcpy(sun_rows, sun.data(), sizeof(sun_rows));
    memcpy(in.sun_color, sun.data() + 32, 12);
    float to_sun[3];
    memcpy(to_sun, sun.data() + 48, 12);
    const float length = std::sqrt(to_sun[0] * to_sun[0] + to_sun[1] * to_sun[1] + to_sun[2] * to_sun[2]);
    for (int i = 0; i < 3; ++i) in.to_sun[i] = to_sun[i] / length;
    in.pre_exposure = pre_exposure;
    std::printf("the sun: Color %.0f %.0f %.0f lux, toward it %.3f %.3f %.3f; PreExposure %.3g\n", in.sun_color[0],
                in.sun_color[1], in.sun_color[2], in.to_sun[0], in.to_sun[1], in.to_sun[2], pre_exposure);
    kalm.check(pre_exposure > 0 && in.sun_color[1] > 0, "no PreExposure or sun");
    // Our heap: the scene depth (0), G-buffers A (1) and B (2), motion vectors (3), emissive UAV (4).
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 5,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
    increment_ = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const auto cpu_slot = [&](UINT i) {
      D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
      h.ptr += SIZE_T{i} * increment_;
      return h;
    };
    gpu.device->CreateShaderResourceView(frames.depth, nullptr, cpu_slot(0));
    gpu.device->CreateShaderResourceView(gbuffer_a, nullptr, cpu_slot(1));
    gpu.device->CreateShaderResourceView(gbuffer_b, nullptr, cpu_slot(2));
    D3D12_SHADER_RESOURCE_VIEW_DESC no_velocity = {};
    no_velocity.Format = DXGI_FORMAT_R16G16_UNORM;
    no_velocity.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    no_velocity.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    no_velocity.Texture2D.MipLevels = 1;
    gpu.device->CreateShaderResourceView(nullptr, &no_velocity, cpu_slot(3));
    // The scene's buffers and the constants of every pass.
    manager.AlphaLimits(in.alpha_limits);
    in.albedo_tile_count = manager.albedo_tiles();
    in.section_slots = manager.section_slots();
    in.environment_instances = traced.instances;
    in.soup_triangles = in.alpha_limits[1];
    in.tlas = manager.tlas()->GetGPUVirtualAddress();
    in.records = manager.records()->GetGPUVirtualAddress();
    in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
    in.masks = manager.masks()->GetGPUVirtualAddress();
    in.albedo_records = manager.albedo_records()->GetGPUVirtualAddress();
    in.albedo_tiles = manager.albedo()->GetGPUVirtualAddress();
    if (albedo_form == 2) in.albedo_tile_count = 0;
    if (albedo_form == 1) {
      std::vector<uint8_t> tiles = kalm.gpu.Read(manager.albedo(), size_t{manager.albedo_tiles()} * kTileBytes);
      FlattenTiles(tiles);
      flat_tiles = kalm.gpu.Default(tiles.data(), tiles.size());
      in.albedo_tiles = flat_tiles->GetGPUVirtualAddress();
    }
    in.section_albedo = manager.section_albedo()->GetGPUVirtualAddress();
    in.soup = manager.soup()->GetGPUVirtualAddress();
    in.sky_level = gi::LevelBuffer()->GetGPUVirtualAddress();
    in.fit = scene_fit::Address();  // zeroed when made: our scene fits until a judgement says otherwise
    in.view = frames.view->GetGPUVirtualAddress();
    in.width = width;
    in.height = height;
    in.out_pitch = width;
    return 0;
  }

  // The game's bakes as its SampleGI has them bound (addon_passes_gi.cpp, BakesAt). False, with why, without them.
  bool BakesBound(bake_grid::Inputs* to, std::string* why) {
    bake_grid::Bindings bindings;
    if (!bake_grid::Describe(dxc, sample.shader().data(), sample.shader().size(), bake_grid::Reader::kSampleGi,
                             &bindings, why))
      return false;
    for (uint32_t t = 0; t < bake_grid::kTables; ++t) {
      uint32_t param = 0, slot = 0;
      if (!sample.SlotOf("srv", bindings.tables[t].reg, bindings.tables[t].space, &param, &slot)) {
        *why = "a table of SampleGI's bakes is not in the dump";
        return false;
      }
      to->tables[t] = sample.SlotHandle(param, slot);
    }
    to->globals = sample.CbvAddress(bindings.globals.reg, bindings.globals.space);
    to->scene_info = sample.CbvAddress(bindings.scene_info.reg, bindings.scene_info.space);
    *why = "SampleGI's constants are not in the dump";
    return to->globals != 0 && to->scene_info != 0;
  }

  // The sky's votes that the frame's gi::RecordSky left for the composite (gi::LevelSettings::votes_at_composite), cast
  // at the game's of the same frame, as the add-on does it (addon_passes_gi.cpp, AtCompositeVotes).
  bool CastVotes(std::string* error) {
    bake_grid::VoteInputs votes;
    return BoundAtComposite(dxc, composite, &votes, error) &&
           composite.Run(composite.shader(), nullptr, error,
                         [&](ID3D12GraphicsCommandList* list) { gi::RecordVotes(list, votes, in.width, in.height); });
  }

 private:
  UINT increment_ = 0;
};

}  // namespace ff7rt::test
