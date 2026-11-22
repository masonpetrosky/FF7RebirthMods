// The scene stage 5's offline tests share (tests/gi_test.cpp, tests/probes_test.cpp): Kalm's (tests/kalm_scene.hpp)
// with stage 4's albedo captured and a check's TLAS (the characters and props in it); the game's composite and
// SampleGI of the same frame (their dumps, tests/dispatch_harness.hpp); the sun's DeferredLightUniforms; our heap of
// the scene depth and SampleGI's own G-buffers A and B (the sun's draw's differ from them on a few distant texels: a
// replay's noise); and `in`, the gi::LightInputs of our passes' tests' form (those heap slots, the scene's buffers,
// the View, the sun, PreExposure, our sky's buffer, the verdict on the scene's fit (scene_fit.hpp, made here), the
// view rect).
// Open takes the tests' first ten arguments: <survey reference> <depth folder> <View cbuffer> <draws reference>
// <G-buffer A raw> <G-buffer B raw> <composite manifest> <SampleGI manifest> <sun's DeferredLightUniforms> <dxc folder>.
// SPDX-License-Identifier: MIT

#pragma once

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "dispatch_harness.hpp"
#include "gi.hpp"
#include "kalm_scene.hpp"
#include "scene_fit.hpp"
#include "shader_reflection.hpp"
#include "textures.hpp"

namespace ff7rt::test {

class GiScene {
 public:
  KalmScene kalm;
  ShaderReflection dxc;
  DispatchHarness composite, sample;
  std::vector<uint8_t> gbuffer_a_raw;
  ID3D12Resource* gbuffer_a = nullptr;
  ID3D12Resource* gbuffer_b = nullptr;
  ID3D12DescriptorHeap* heap = nullptr;  // the scene depth (0), G-buffers A (1) and B (2)
  capture::CheckResult traced;           // the check whose TLAS our rays trace
  float pre_exposure = 0;                // the composite's View_PreExposure
  gi::LightInputs in;
  uint32_t width = 0, height = 0;
  size_t pixels = 0;
  // Set before Open: the frame's other environment chains (KalmScene::more_surveys, tools/export_chains_f8775.sh), so
  // that the scene holds the whole view; their materials' albedo and a masked chain's masks are captured too.
  std::vector<std::string> more_surveys;

  GiScene() = default;
  GiScene(const GiScene&) = delete;
  GiScene& operator=(const GiScene&) = delete;
  ~GiScene() {
    for (IUnknown* p : {static_cast<IUnknown*>(gbuffer_a), static_cast<IUnknown*>(gbuffer_b),
                        static_cast<IUnknown*>(heap)})
      if (p != nullptr) p->Release();
  }

  // The GPU handle of the heap's slot `i`.
  D3D12_GPU_DESCRIPTOR_HANDLE Slot(UINT i) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64{i} * increment_;
    return h;
  }

  // 0 when set up; else the test's exit code (2: missing inputs, 1: a check failed), the reason printed.
  int Open(char* const* paths, bool gbv) {
    std::string error;
    kalm.more_surveys = more_surveys;
    if (!kalm.Open(paths[0], paths[1], paths[2], paths[3], gbv, &error)) {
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
    // Stage 4's albedo: the materials the base pass's batch draws captured (tests/albedo_test.cpp), then a check with
    // the characters and props and every mask in: our rays trace its TLAS, before any more frames run.
    // Lines of a reference file that begin with `word`.
    const auto count_lines = [](const std::filesystem::path& file_path, const char* first) {
      std::ifstream file(file_path);
      std::string line, word;
      size_t n = 0;
      while (std::getline(file, line)) {
        std::istringstream words(line);
        n += words >> word && word == first;
      }
      return n;
    };
    size_t drawn = count_lines(std::filesystem::path(paths[0]) / "albedo" / "expected.txt", "material");
    if (drawn == 0) {
      std::printf("the fake game has no albedo capture (its \"albedo\" folder)\n");
      return 2;
    }
    size_t masks = 0;
    for (const std::string& more : more_surveys) {
      drawn += count_lines(std::filesystem::path(more) / "albedo" / "expected.txt", "material");
      masks += count_lines(std::filesystem::path(more) / "masked" / "expected.txt", "mask");
    }
    frames.RunUntil([&]() { return manager.stats().albedo_tiles + manager.stats().albedo_none >= drawn; },
                    more_surveys.empty() ? 100 : 400, "the materials' albedo captured");
    if (masks > 0) {  // a masked chain's masks, at its masked prepass (tests/masked_scene_test.cpp)
      frames.masked = true;
      frames.RunUntil(
          [&]() {
            const capture::Manager::Stats st = manager.stats();
            return st.masks_masked + st.masks_opaque + st.masks_transparent >= masks;
          },
          200, "the masked chains' masks captured");
    }
    for (int i = 0; i < 5; ++i) frames.Run();  // the records written at a close after the round's readback
    {
      const capture::Manager::Stats st = manager.stats();
      std::printf("the capture: %llu BLASes built (%llu triangles), copies done %llu, decodes done %llu, cuts done %llu; "
                  "no room %llu, out of range %llu, sizes differ %llu, no status %llu; meshes finer %llu, coarser %llu, "
                  "unexpected %llu; groups new %llu, dropped %llu\n",
                  static_cast<unsigned long long>(st.blas_built), static_cast<unsigned long long>(st.blas_triangles),
                  static_cast<unsigned long long>(st.copies_done), static_cast<unsigned long long>(st.decodes_done),
                  static_cast<unsigned long long>(st.cuts_done), static_cast<unsigned long long>(st.no_room),
                  static_cast<unsigned long long>(st.out_of_range), static_cast<unsigned long long>(st.sizes_differ),
                  static_cast<unsigned long long>(st.no_status), static_cast<unsigned long long>(st.meshes_finer),
                  static_cast<unsigned long long>(st.meshes_coarser),
                  static_cast<unsigned long long>(st.meshes_unexpected),
                  static_cast<unsigned long long>(st.groups_new), static_cast<unsigned long long>(st.groups_dropped));
    }
    if (!more_surveys.empty())
      std::printf("the whole view: %zu more chains, %zu materials' albedo (%llu tiles, %llu none), %zu masks (%llu "
                  "masked)\n",
                  more_surveys.size(), drawn, static_cast<unsigned long long>(manager.stats().albedo_tiles),
                  static_cast<unsigned long long>(manager.stats().albedo_none), masks,
                  static_cast<unsigned long long>(manager.stats().masks_masked));
    kalm.CheckWithDraws(8, true);
    if (frames.checks.empty()) {
      std::printf("no check\n");
      return 1;
    }
    traced = frames.checks.back();
    std::printf("the scene: %u environment instances, %u character and prop instances; albedo tiles %u\n",
                traced.instances, traced.draw_instances, manager.albedo_tiles());
    // The game's composite and SampleGI of the same frame.
    const std::filesystem::path dirs[] = {paths[9]};
    if (!dxc.Initialize(dirs, 1, &error) || !composite.Load(gpu, paths[6], &error) ||
        !sample.Load(gpu, paths[7], &error)) {
      std::printf("%s\n", error.c_str());
      return 2;
    }
    if (!gi::Initialize(gpu.device, &error) || !scene_fit::Initialize(gpu.device, &error)) {
      std::printf("our passes: %s\n", error.c_str());
      return 2;
    }
    // The composite's View: PreExposure (+2628).
    const std::vector<uint8_t> composite_view =
        ReadFile(std::filesystem::path(paths[6]).parent_path() / "cb_Compute_View.bin");
    if (composite_view.size() >= 2632) memcpy(&pre_exposure, composite_view.data() + 2628, 4);
    memcpy(in.sun_color, sun.data() + 32, 12);
    float to_sun[3];
    memcpy(to_sun, sun.data() + 48, 12);
    const float length = std::sqrt(to_sun[0] * to_sun[0] + to_sun[1] * to_sun[1] + to_sun[2] * to_sun[2]);
    for (int i = 0; i < 3; ++i) in.to_sun[i] = to_sun[i] / length;
    in.pre_exposure = pre_exposure;
    std::printf("the sun: Color %.0f %.0f %.0f lux, toward it %.3f %.3f %.3f; PreExposure %.3g\n", in.sun_color[0],
                in.sun_color[1], in.sun_color[2], in.to_sun[0], in.to_sun[1], in.to_sun[2], pre_exposure);
    kalm.check(pre_exposure > 0 && in.sun_color[1] > 0, "no PreExposure or sun");
    // Our heap: the scene depth, G-buffers A and B.
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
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

 private:
  UINT increment_ = 0;
};

}  // namespace ff7rt::test
