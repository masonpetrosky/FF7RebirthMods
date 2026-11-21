// Offline test of stage 5 step 2a, our first light (src/gi.hlsl; docs/plan.md, stage 5, "Step 2"), on the Kalm frame's
// scene (tests/kalm_scene.hpp, with stage 4's albedo captured and the characters and props in the last check's TLAS),
// the game's sun (its light draw's DeferredLightUniforms) and the game's SampleGI and ambient composite of the same
// frame (their dumps, tests/dispatch_harness.hpp). Checked:
//   Hit normals (the brief's 4): the camera's own rays to its surface points (tests/gi_reference.hlsl, Normals); where
//      one hits our environment and the depth's geometric normal is within 5 degrees of G-buffer A's (no normal map's
//      tilt), the hit triangle's normal (gi_light.hlsli) against G-buffer A's: the median within 10 degrees.
//   The sky (the brief's 3, after the game's fallback cube turned out a capture of the town, not the sky): SampleGI
//      offline, then what the add-on records after it (gi::RecordAtSampleGi: Calibrate's votes from the bake, Level,
//      our light into B) through SampleGI's own descriptors of the depth, G-buffers A and B, B's UAV and its View, in 8
//      frames (the votes gather over them). The sky's luminance then against the bake's on the surfaces facing up that
//      it lights most (their brightest tenth's mean): within a factor of 2; its colour (each channel over the
//      luminance) against the bake's mean over all surfaces facing up: within 0.2. (Not the brightest tenth's colour:
//      in the bake the brightest are the warmest, sunlit walls' bounce on them, Kalm's blue over luminance 1.10 at the
//      brightest 1% against 1.38 over all; that reference first gave 0.205 off.) The calibration's votes in one frame
//      are reported.
//   The game form: B as the last frame's block wrote it against PreExposure x the tests' form (one ray, the same frame
//      and sky): its colour within B's rounding to half floats (2^-9 of the larger), its alpha the marker wherever
//      SampleGI's was valid and the depth is not the sky's, the rest untouched, A untouched.
//   No bias (the brief's 1): ours (the tests' form, 4 rays a frame over 256 frames: 1,024 a pixel, the R2 sequence)
//      against the reference (tests/gi_reference.hlsl, Reference: rays uniform over the hemisphere by PCG, the same
//      sky: 1,024 a pixel), at every fourth pixel each way; per 64 x 64 tile with light, the sum of ours' luminance over
//      the reference's: the median within 2% of 1. The noise of one frame of one ray is reported.
//   Units (the brief's 2): ours (PreExposure x the mean: one bounce of the sun plus the sky) against the game's diffuse
//      before its AO (the composite's sum, composite_patch's kDebugSum) where the game's AO is at least 0.95 and the
//      game has diffuse light: the median of ours over the game's within 0.25-4 (a pi or the pre-exposure wrong would
//      fall out; the bake has more bounces and the game's own tuning, and Kalm's scene here holds two of the town's
//      groups, so no closer match is asked).
// gi_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw> <G-buffer B raw>
//         <composite manifest> <SampleGI manifest> <sun's DeferredLightUniforms> <dxc folder> [--gbv]
//         [--images <prefix>]
//   The G-buffer raws are SampleGI's own (its dump's t0 and t1: the sun's draw's differ from them on a few distant
//   texels, a replay's noise).
//   --images: PFM pictures (linear, float RGB): <prefix>_ours.pfm (PreExposure x ours, 1,024 rays a pixel), _game.pfm
//   (the game's sum), _one.pfm (one frame of one ray); tools/pfm_png.py shows them.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "composite_patch.hpp"
#include "compute.hpp"
#include "dispatch_harness.hpp"
#include "gi.hpp"
#include "kGiLightAccumulate.h"
#include "kGiNormals.h"
#include "kGiReference.h"
#include "kalm_scene.hpp"
#include "shader_reflection.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace {

float HalfToFloat(uint16_t h) {
  const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 31, mantissa = h & 1023;
  float value;
  if (exponent == 0)
    value = std::ldexp(static_cast<float>(mantissa), -24);
  else if (exponent == 31)
    value = mantissa == 0 ? INFINITY : NAN;
  else
    value = std::ldexp(static_cast<float>(mantissa | 1024), static_cast<int>(exponent) - 25);
  return sign != 0 ? -value : value;
}

float Half(const std::vector<uint8_t>& image, size_t texel, int c) {
  uint16_t h;
  memcpy(&h, image.data() + texel * 8 + c * 2, 2);
  return HalfToFloat(h);
}

double Luminance(double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }

double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}

// A portable float map: float RGB rows, bottom row first.
void WritePfm(const std::string& path, uint32_t width, uint32_t height, const std::vector<float>& rgb) {
  std::ofstream f(path, std::ios::binary);
  const std::string header = "PF\n" + std::to_string(width) + " " + std::to_string(height) + "\n-1.0\n";
  f.write(header.data(), static_cast<std::streamsize>(header.size()));
  for (uint32_t y = height; y-- > 0;)
    f.write(reinterpret_cast<const char*>(rgb.data() + size_t{y} * width * 3), std::streamsize{width} * 12);
}

template <typename T>
T At(const std::vector<uint8_t>& bytes, size_t offset) {
  T v{};
  if (offset + sizeof(T) <= bytes.size()) memcpy(&v, bytes.data() + offset, sizeof(T));
  return v;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 11) {
    std::printf("usage: gi_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw> "
                "<G-buffer B raw> <composite manifest> <SampleGI manifest> <sun's DeferredLightUniforms> "
                "<dxc folder> [--gbv] [--images <prefix>]\n");
    return 2;
  }
  bool gbv = false;
  std::string images;
  for (int i = 11; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--images" && i + 1 < argc) images = argv[++i];
  }
  ff7rt::test::KalmScene kalm;
  std::string error;
  if (!kalm.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = kalm.gpu;
  ff7rt::test::Checks& check = kalm.check;
  ff7rt::capture::Manager& manager = kalm.manager;
  ff7rt::test::FakeFrames& frames = kalm.frames();
  const uint32_t width = kalm.width, height = kalm.height;
  const size_t pixels = size_t{width} * height;
  const std::vector<uint8_t> gbuffer_a_raw = ff7rt::test::ReadFile(argv[5]);
  ID3D12Resource* gbuffer_a = ff7rt::test::PixelTexture(gpu, gbuffer_a_raw, width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  ID3D12Resource* gbuffer_b =
      ff7rt::test::PixelTexture(gpu, ff7rt::test::ReadFile(argv[6]), width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  const std::vector<uint8_t> sun = ff7rt::test::ReadFile(argv[9]);
  if (gbuffer_a == nullptr || gbuffer_b == nullptr || sun.size() < 112 || gbuffer_a_raw.size() < pixels * 4) {
    std::printf("missing inputs\n");
    return 2;
  }

  // Stage 4's albedo: the materials the base pass's batch draws captured (tests/albedo_test.cpp), then a check with
  // the characters and props and every mask in: our rays trace its TLAS, before any more frames run.
  size_t drawn = 0;
  {
    std::ifstream file(std::filesystem::path(argv[1]) / "albedo" / "expected.txt");
    std::string line, word;
    while (std::getline(file, line)) {
      std::istringstream in(line);
      drawn += in >> word && word == "material";
    }
  }
  if (drawn == 0) {
    std::printf("the fake game has no albedo capture (its \"albedo\" folder)\n");
    return 2;
  }
  frames.RunUntil([&]() { return manager.stats().albedo_tiles + manager.stats().albedo_none >= drawn; }, 100,
                  "the materials' albedo captured");
  for (int i = 0; i < 5; ++i) frames.Run();  // the records written at a close after the round's readback
  kalm.CheckWithDraws(8, true);
  if (frames.checks.empty()) {
    std::printf("no check\n");
    return 1;
  }
  const ff7rt::capture::CheckResult traced = frames.checks.back();
  std::printf("the scene: %u environment instances, %u character and prop instances; albedo tiles %u\n",
              traced.instances, traced.draw_instances, manager.albedo_tiles());

  // The game's composite and SampleGI of the same frame.
  ff7rt::ShaderReflection dxc;
  const std::filesystem::path dirs[] = {argv[10]};
  ff7rt::test::DispatchHarness composite, sample;
  if (!dxc.Initialize(dirs, 1, &error) || !composite.Load(gpu, argv[7], &error) || !sample.Load(gpu, argv[8], &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  if (!ff7rt::gi::Initialize(gpu.device, &error)) {
    std::printf("our passes: %s\n", error.c_str());
    return 2;
  }
  // The composite's View: PreExposure (+2628).
  const std::vector<uint8_t> composite_view =
      ff7rt::test::ReadFile(std::filesystem::path(argv[7]).parent_path() / "cb_Compute_View.bin");
  const float pre_exposure = At<float>(composite_view, 2628);
  ff7rt::gi::LightInputs in;
  memcpy(in.sun_color, sun.data() + 32, 12);
  float to_sun[3];
  memcpy(to_sun, sun.data() + 48, 12);
  const float length = std::sqrt(to_sun[0] * to_sun[0] + to_sun[1] * to_sun[1] + to_sun[2] * to_sun[2]);
  for (int i = 0; i < 3; ++i) in.to_sun[i] = to_sun[i] / length;
  in.pre_exposure = pre_exposure;
  std::printf("the sun: Color %.0f %.0f %.0f lux, toward it %.3f %.3f %.3f; PreExposure %.3g\n", in.sun_color[0],
              in.sun_color[1], in.sun_color[2], in.to_sun[0], in.to_sun[1], in.to_sun[2], pre_exposure);
  check(pre_exposure > 0 && in.sun_color[1] > 0, "no PreExposure or sun");

  // Our heap: the scene depth, G-buffers A and B.
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const auto cpu_slot = [&](UINT i) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T{i} * increment;
    return h;
  };
  const auto gpu_slot = [&](UINT i) {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64{i} * increment;
    return h;
  };
  gpu.device->CreateShaderResourceView(frames.depth, nullptr, cpu_slot(0));
  gpu.device->CreateShaderResourceView(gbuffer_a, nullptr, cpu_slot(1));
  gpu.device->CreateShaderResourceView(gbuffer_b, nullptr, cpu_slot(2));
  ID3D12Resource* const level_buffer = ff7rt::gi::LevelBuffer();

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
  in.sky_level = level_buffer->GetGPUVirtualAddress();
  in.view = frames.view->GetGPUVirtualAddress();
  in.width = width;
  in.height = height;
  in.out_pitch = width;

  // The tests' passes: their root signature (tests/gi_reference.hlsl).
  D3D12_DESCRIPTOR_RANGE1 textures = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0,
                                      D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&textures)};
  for (UINT t = 3; t <= 10; ++t) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  constexpr UINT kTestConstants = ff7rt::gi::kLightConstants + 6;
  params.push_back(ff7rt::compute::RootConstants(0, 99, kTestConstants));
  ID3D12RootSignature* test_root = ff7rt::compute::MakeRootSignature(gpu.device, params, "the GI test's", &error);
  const auto pso = [&](const void* code, size_t size, const char* name) {
    return test_root == nullptr ? nullptr : ff7rt::compute::MakePipeline(gpu.device, test_root, code, size, name, &error);
  };
  ID3D12PipelineState* reference_pso = pso(kGiReference, sizeof(kGiReference), "the reference");
  ID3D12PipelineState* normals_pso = pso(kGiNormals, sizeof(kGiNormals), "the hit normals");
  ID3D12PipelineState* accumulate_pso = ff7rt::compute::MakePipeline(
      gpu.device, ff7rt::gi::LightRoot(), kGiLightAccumulate, sizeof(kGiLightAccumulate), "ours (tests' form)", &error);
  if (reference_pso == nullptr || normals_pso == nullptr || accumulate_pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  // The tests' passes' bindings: `out` u1, after Light's constants the reference's own (the sky's colour).
  const auto bind_test = [&](ID3D12GraphicsCommandList* list, ID3D12PipelineState* state, ID3D12Resource* out,
                             const ff7rt::gi::LightInputs& li, const float sky_color[3], uint32_t step,
                             uint32_t ref_pitch, uint32_t seed) {
    list->SetDescriptorHeaps(1, &heap);
    list->SetComputeRootSignature(test_root);
    list->SetPipelineState(state);
    list->SetComputeRootDescriptorTable(0, gpu_slot(0));
    const D3D12_GPU_VIRTUAL_ADDRESS views[8] = {li.tlas,         li.records,        li.uv_soup, li.masks,
                                                li.albedo_records, li.albedo_tiles, li.section_albedo, li.soup};
    for (UINT i = 0; i < 8; ++i) list->SetComputeRootShaderResourceView(1 + i, views[i]);
    list->SetComputeRootUnorderedAccessView(9, out->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(10, li.view);
    uint32_t constants[kTestConstants] = {};
    ff7rt::gi::PackLightConstants(li, constants);
    memcpy(&constants[ff7rt::gi::kLightConstants], sky_color, 12);
    constants[ff7rt::gi::kLightConstants + 3] = step;
    constants[ff7rt::gi::kLightConstants + 4] = ref_pitch;
    constants[ff7rt::gi::kLightConstants + 5] = seed;
    list->SetComputeRoot32BitConstants(11, kTestConstants, constants, 0);
  };

  // Hit normals.
  {
    ID3D12Resource* out = gpu.Uav(pixels * 16);
    const float no_sky[3] = {0, 0, 0};
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      bind_test(list, normals_pso, out, in, no_sky, 0, 0, 0);
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
    const std::vector<float> n = gpu.ReadArray<float>(out, pixels * 4);
    out->Release();
    std::vector<double> flat;
    size_t surfaces = 0, environment = 0, characters = 0;
    for (size_t i = 0; i < pixels; ++i) {
      const float hit = n[i * 4], geometric = n[i * 4 + 1], kind = n[i * 4 + 2];
      if (geometric < 0) continue;  // the sky
      ++surfaces;
      if (kind == 2) ++characters;
      if (kind != 1) continue;
      ++environment;
      if (geometric <= 5) flat.push_back(hit);
    }
    const double median = Percentile(flat, 0.5), p90 = Percentile(flat, 0.9);
    std::printf("hit normals: of %zu surface pixels the camera's ray hits our environment at %zu, a character or prop "
                "at %zu; where the depth's geometric normal is within 5 degrees of G-buffer A's (%zu), the hit "
                "triangle's normal is %.2f degrees off G-buffer A's at the median, %.2f at the 90th percentile\n",
                surfaces, environment, characters, flat.size(), median, p90);
    check(flat.size() > surfaces / 10 && median <= 10, "the hit triangles' normals are more than 10 degrees off");
  }

  // The sky and the game form: SampleGI offline, then the add-on's block after it.
  uint32_t pd = 0, sd = 0, pa = 0, sa = 0, pb = 0, sb = 0, pu = 0, su = 0;
  const bool found = sample.SlotOf("srv", 3, 0, &pd, &sd) && sample.SlotOf("srv", 0, 0, &pa, &sa) &&
                     sample.SlotOf("srv", 1, 0, &pb, &sb) && sample.SlotOf("uav", 1, 0, &pu, &su) &&
                     sample.CbvAddress(1, 0) != 0 && sample.uav_count() == 2;
  check(found, "SampleGI's depth (t3), G-buffers (t0, t1), B (u1) or View (b1) not where they were");
  if (!found) return 1;
  std::vector<uint8_t> a_game, a_ours;
  if (!sample.Run(sample.shader(), &a_game, &error)) {
    std::printf("SampleGI: %s\n", error.c_str());
    return 1;
  }
  const std::vector<uint8_t> b_game = sample.UavTexels(1);
  ff7rt::gi::LightInputs game_in = in;
  game_in.depth = sample.SlotHandle(pd, sd);
  game_in.gbuffer_a = sample.SlotHandle(pa, sa);
  game_in.gbuffer_b = sample.SlotHandle(pb, sb);
  game_in.b = sample.SlotHandle(pu, su);
  game_in.view = sample.CbvAddress(1, 0);
  game_in.rays = 1;
  // The calibration alone first: its votes in one frame (the histograms before Level reads and clears them).
  {
    ff7rt::gi::LightInputs calibrate_in = game_in;
    calibrate_in.histogram = ff7rt::gi::HistogramBuffer()->GetGPUVirtualAddress();
    std::vector<uint8_t> ignored;
    if (!sample.Run(sample.shader(), &ignored, &error,
                    [&](ID3D12GraphicsCommandList* list) { ff7rt::gi::RecordCalibrate(list, calibrate_in); })) {
      std::printf("SampleGI and the calibration: %s\n", error.c_str());
      return 1;
    }
    const std::vector<uint32_t> votes = gpu.ReadArray<uint32_t>(ff7rt::gi::HistogramBuffer(), ff7rt::gi::kLevelBins);
    uint64_t total = 0;
    for (const uint32_t v : votes) total += v;
    std::printf("the calibration alone: %llu votes in a frame (pixels of its grid that see the sky in 80%% of their "
                "rays)\n",
                static_cast<unsigned long long>(total));
    ID3D12Resource* zeros = gpu.Upload(std::vector<uint32_t>(size_t{ff7rt::gi::kLevelBins} * 3, 0));
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(ff7rt::gi::HistogramBuffer(), 0, zeros, 0, uint64_t{ff7rt::gi::kLevelBins} * 3 * 4);
    });
    zeros->Release();
  }
  // The add-on's block in frames 0-7 (each SampleGI's run gives B the bake again): the votes gather, the sky moves.
  constexpr uint32_t kBlockFrames = 8;
  const ff7rt::gi::LevelSettings level_settings;
  std::vector<uint32_t> first_block_sky;  // the sky as the first block left it
  for (uint32_t f = 0; f < kBlockFrames; ++f) {
    game_in.frame = f;
    if (!sample.Run(sample.shader(), &a_ours, &error, [&](ID3D12GraphicsCommandList* list) {
          ff7rt::gi::RecordAtSampleGi(list, game_in, level_settings);
        })) {
      std::printf("SampleGI and ours: %s\n", error.c_str());
      return 1;
    }
    if (f == 0) first_block_sky = gpu.ReadArray<uint32_t>(level_buffer, 4);
  }
  const std::vector<uint8_t> b_ours = sample.UavTexels(1);
  const std::vector<uint32_t> level_words = gpu.ReadArray<uint32_t>(level_buffer, 4);
  {
    // The log's sky (gi::ReadSky): the readback ring's oldest slot, after these 8 blocks the first block's.
    float ring_sky[3] = {};
    uint32_t ring_updates = 0;
    const bool read = ff7rt::gi::ReadSky(ring_sky, &ring_updates);
    const bool same = read && first_block_sky.size() == 4 && memcmp(ring_sky, first_block_sky.data(), 12) == 0 &&
                      ring_updates == first_block_sky[3];
    std::printf("the log's sky after %u blocks: %s (%.0f %.0f %.0f nits, %u updates)\n", kBlockFrames,
                !read ? "not read" : same ? "the first block's exactly" : "NOT the first block's", ring_sky[0],
                ring_sky[1], ring_sky[2], ring_updates);
    check(same, "the log's sky is not what the first block left");
  }
  float sky[3];
  memcpy(sky, level_words.data(), 12);
  {
    // The bake's own: its light on surfaces facing up (G-buffer A), the brightest tenth of them, their mean.
    std::vector<double> up;
    for (size_t p = 0; p < pixels; ++p) {
      uint32_t a;
      memcpy(&a, gbuffer_a_raw.data() + p * 4, 4);
      const double nz = ((a >> 20) & 1023) / 1023.0 * 2 - 1;
      if (nz > 0.95 && Half(b_game, p, 3) != 0)
        up.push_back(Luminance(Half(b_game, p, 0), Half(b_game, p, 1), Half(b_game, p, 2)));
    }
    const double cut = Percentile(up, 0.9);
    double brightest[3] = {0, 0, 0}, all[3] = {0, 0, 0};
    size_t open = 0, facing_up = 0;
    for (size_t p = 0; p < pixels; ++p) {
      uint32_t a;
      memcpy(&a, gbuffer_a_raw.data() + p * 4, 4);
      const double nz = ((a >> 20) & 1023) / 1023.0 * 2 - 1;
      if (nz <= 0.95 || Half(b_game, p, 3) == 0) continue;
      ++facing_up;
      for (int c = 0; c < 3; ++c) all[c] += Half(b_game, p, c) / pre_exposure;
      if (Luminance(Half(b_game, p, 0), Half(b_game, p, 1), Half(b_game, p, 2)) < cut) continue;
      for (int c = 0; c < 3; ++c) brightest[c] += Half(b_game, p, c) / pre_exposure;
      ++open;
    }
    for (int c = 0; c < 3; ++c) {
      brightest[c] /= std::max<size_t>(open, 1);
      all[c] /= std::max<size_t>(facing_up, 1);
    }
    const double sky_lum = Luminance(sky[0], sky[1], sky[2]);
    const double brightest_lum = Luminance(brightest[0], brightest[1], brightest[2]);
    const double all_lum = Luminance(all[0], all[1], all[2]);
    double colour_off = 0;
    for (int c = 0; c < 3; ++c) colour_off = std::max(colour_off, std::fabs(sky[c] / sky_lum - all[c] / all_lum));
    std::printf("the sky after %u frames: %.0f %.0f %.0f nits (luminance %.0f), from %u updates; the bake on the %zu "
                "surfaces facing up it lights most: luminance %.0f; its colour over all %zu facing up: %.3f %.3f %.3f, "
                "ours %.3f %.3f %.3f (over the luminance), apart by %.3f at most\n",
                kBlockFrames, sky[0], sky[1], sky[2], sky_lum, level_words[3], open, brightest_lum, facing_up,
                all[0] / all_lum, all[1] / all_lum, all[2] / all_lum, sky[0] / sky_lum, sky[1] / sky_lum,
                sky[2] / sky_lum, colour_off);
    check(level_words[3] >= 1 && brightest_lum > 0 && sky_lum >= brightest_lum / 2 && sky_lum <= brightest_lum * 2 &&
              colour_off <= 0.2,
          "the sky's luminance is not within a factor of 2 of the bake's, or its colour is off by more than 0.2");
  }

  // Ours in the tests' form with that sky: 1,024 rays a pixel, and one ray of the block's last frame.
  constexpr uint32_t kStep = 4, kFrames = 256, kRaysAFrame = 4, kRefDispatches = 32, kRefSamples = 32;
  const auto run_ours = [&](ID3D12Resource* sum, uint32_t rays, uint32_t frames_count, uint32_t first_frame = 0) {
    for (uint32_t f = 0; f < frames_count; f += 4)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        for (uint32_t g = f; g < std::min(f + 4, frames_count); ++g) {
          ff7rt::gi::LightInputs li = in;
          li.rays = rays;
          li.frame = first_frame + g;
          li.depth = gpu_slot(0);
          li.gbuffer_a = gpu_slot(1);
          li.gbuffer_b = gpu_slot(2);
          list->SetDescriptorHeaps(1, &heap);
          ff7rt::gi::BindLight(list, li);
          list->SetComputeRootUnorderedAccessView(ff7rt::gi::kParamOut, sum->GetGPUVirtualAddress());
          list->SetPipelineState(accumulate_pso);
          list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
          ff7rt::compute::UavBarrier(list);
        }
      });
    return gpu.ReadArray<float>(sum, pixels * 4);
  };
  ID3D12Resource* ours_sum = gpu.Uav(pixels * 16);
  const std::vector<float> ours = run_ours(ours_sum, kRaysAFrame, kFrames);
  ID3D12Resource* one_sum = gpu.Uav(pixels * 16);
  const std::vector<float> one = run_ours(one_sum, 1, 1, kBlockFrames - 1);  // the block's last frame
  const auto ours_mean = [&](size_t p, int c) { return ours[p * 4 + 3] > 0 ? ours[p * 4 + c] / ours[p * 4 + 3] : 0.0f; };

  // The game form: B as the block's last frame wrote it against PreExposure x the tests' form.
  {
    size_t marked = 0, valid = 0, colour_off = 0, alpha_off = 0, untouched_off = 0, shown = 0;
    for (size_t p = 0; p < pixels && p * 8 < b_ours.size(); ++p) {
      const bool sky_pixel = one[p * 4 + 3] <= 0;
      const bool was_valid = Half(b_game, p, 3) != 0;
      valid += was_valid;
      if (!was_valid || sky_pixel) {
        untouched_off += memcmp(b_ours.data() + p * 8, b_game.data() + p * 8, 8) != 0;
        continue;
      }
      ++marked;
      alpha_off += Half(b_ours, p, 3) != 2;
      for (int c = 0; c < 3; ++c) {
        const double want = pre_exposure * one[p * 4 + c], got = Half(b_ours, p, c);
        const bool off = std::fabs(got - want) > std::max(std::fabs(got), std::fabs(want)) / 512 + 1e-6;
        colour_off += off;
        if (off && shown++ < 6)
          std::printf("  texel %zu,%zu channel %d: B %.6g, PreExposure x the tests' form %.6g\n", p % width,
                      p / width, c, got, want);
      }
    }
    const bool a_moved = memcmp(a_ours.data(), a_game.data(), std::min(a_ours.size(), a_game.size())) != 0;
    std::printf("the game form: B written on %zu texels (SampleGI's valid %zu): its colour unlike PreExposure x the "
                "tests' form on %zu channels, its alpha not the marker on %zu; texels left alone changed %zu; A "
                "changed %s\n",
                marked, valid, colour_off, alpha_off, untouched_off, a_moved ? "yes" : "no");
    check(marked > pixels / 2 && colour_off == 0 && alpha_off == 0 && untouched_off == 0 && !a_moved,
          "the game form does not write what the tests' form computes");
  }

  // No bias: ours against the reference (the same sky) at every fourth pixel each way.
  const uint32_t ref_w = (width + kStep / 2 - 1) / kStep, ref_h = (height + kStep / 2 - 1) / kStep;
  ID3D12Resource* ref_sum = gpu.Uav(size_t{ref_w} * ref_h * 16);
  for (uint32_t d = 0; d < kRefDispatches; d += 4)
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      for (uint32_t e = d; e < d + 4; ++e) {
        ff7rt::gi::LightInputs li = in;
        li.rays = kRefSamples;
        li.frame = e;
        bind_test(list, reference_pso, ref_sum, li, sky, kStep, ref_w, 0x5EEDu);
        list->Dispatch((ref_w + 7) / 8, (ref_h + 7) / 8, 1);
        ff7rt::compute::UavBarrier(list);
      }
    });
  const std::vector<float> ref = gpu.ReadArray<float>(ref_sum, size_t{ref_w} * ref_h * 4);
  {
    constexpr uint32_t kTile = 64;
    const uint32_t tiles_x = (width + kTile - 1) / kTile, tiles_y = (height + kTile - 1) / kTile;
    std::vector<double> ours_tile(size_t{tiles_x} * tiles_y, 0), ref_tile(ours_tile.size(), 0);
    std::vector<uint32_t> count(ours_tile.size(), 0);
    for (uint32_t j = 0; j < ref_h; ++j)
      for (uint32_t i = 0; i < ref_w; ++i) {
        const float* r = ref.data() + (size_t{j} * ref_w + i) * 4;
        const uint32_t x = i * kStep + kStep / 2, y = j * kStep + kStep / 2;
        const size_t p = size_t{y} * width + x;
        if (r[3] <= 0 || ours[p * 4 + 3] <= 0) continue;  // the sky
        const size_t t = size_t{y / kTile} * tiles_x + x / kTile;
        ref_tile[t] += Luminance(r[0], r[1], r[2]) / r[3];
        ours_tile[t] += Luminance(ours_mean(p, 0), ours_mean(p, 1), ours_mean(p, 2));
        ++count[t];
      }
    std::vector<double> ratios;
    for (size_t t = 0; t < ours_tile.size(); ++t)
      if (count[t] >= 64 && ref_tile[t] > count[t] * 1e-3) ratios.push_back(ours_tile[t] / ref_tile[t] - 1);
    const double median = Percentile(ratios, 0.5);
    std::printf("no bias: in %zu tiles of 64 x 64 with light, ours' luminance over the reference's minus 1 at the "
                "10th, 50th, 90th percentiles %+.4f %+.4f %+.4f\n",
                ratios.size(), Percentile(ratios, 0.1), median, Percentile(ratios, 0.9));
    check(ratios.size() > 100 && std::fabs(median) <= 0.02, "ours is biased against the reference by more than 2%");
    // One frame of one ray against the 1,024 rays' mean: what Ray Reconstruction is given.
    std::vector<double> relative;
    double sq = 0, ref_sq = 0;
    for (size_t p = 0; p < pixels; ++p) {
      if (ours[p * 4 + 3] <= 0 || one[p * 4 + 3] <= 0) continue;
      const double m = Luminance(ours_mean(p, 0), ours_mean(p, 1), ours_mean(p, 2));
      const double o = Luminance(one[p * 4], one[p * 4 + 1], one[p * 4 + 2]);
      if (m <= 0) continue;
      relative.push_back(std::fabs(o - m) / m);
      sq += (o - m) * (o - m);
      ref_sq += m * m;
    }
    std::printf("one frame of one ray: its luminance off the 1,024 rays' mean by %.2f at the median (relative), %.2f "
                "at the 90th percentile; relative RMS %.2f\n",
                Percentile(relative, 0.5), Percentile(relative, 0.9), ref_sq > 0 ? std::sqrt(sq / ref_sq) : 0.0);
  }

  // Units: ours against the game's diffuse before its AO where the game's AO is at least 0.95.
  std::vector<uint8_t> game_sum;
  {
    std::vector<uint8_t> sum_code;
    std::string why;
    const std::vector<uint8_t>& code = composite.shader();
    if (!ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kDebugSum, &sum_code, &why) ||
        !composite.Run(sum_code, &game_sum, &error)) {
      std::printf("the composite's sum: %s%s\n", why.c_str(), error.c_str());
      return 1;
    }
    const std::vector<uint8_t> ao = composite.TextureTexels(composite.TextureAt(0, 10));
    std::vector<double> ratios;
    for (size_t p = 0; p < pixels && p < ao.size() && p * 8 < game_sum.size(); ++p) {
      if (ao[p] < 243 || ours[p * 4 + 3] <= 0) continue;
      const double game = Luminance(Half(game_sum, p, 0), Half(game_sum, p, 1), Half(game_sum, p, 2));
      if (!(game > 0)) continue;
      const double mine = pre_exposure * Luminance(ours_mean(p, 0), ours_mean(p, 1), ours_mean(p, 2));
      ratios.push_back(mine / game);
    }
    const double median = Percentile(ratios, 0.5);
    std::printf("units: where the game's AO is at least 0.95 (%zu texels with diffuse light), ours (one bounce of the "
                "sun plus the sky) over the game's diffuse before its AO at the 10th, 50th, 90th percentiles %.3f "
                "%.3f %.3f\n",
                ratios.size(), Percentile(ratios, 0.1), median, Percentile(ratios, 0.9));
    check(ratios.size() > 1000 && median >= 0.25 && median <= 4, "ours is not within 0.25-4 of the game's light");
  }

  if (!images.empty()) {
    std::vector<float> ours_rgb(pixels * 3), game_rgb(pixels * 3), one_rgb(pixels * 3);
    for (size_t p = 0; p < pixels; ++p)
      for (int c = 0; c < 3; ++c) {
        ours_rgb[p * 3 + c] = pre_exposure * ours_mean(p, c);
        game_rgb[p * 3 + c] = p * 8 < game_sum.size() ? Half(game_sum, p, c) : 0;
        one_rgb[p * 3 + c] = pre_exposure * one[p * 4 + c];
      }
    WritePfm(images + "_ours.pfm", width, height, ours_rgb);
    WritePfm(images + "_game.pfm", width, height, game_rgb);
    WritePfm(images + "_one.pfm", width, height, one_rgb);
  }

  for (ID3D12Resource* r : {ours_sum, one_sum, ref_sum, gbuffer_a, gbuffer_b}) r->Release();
  heap->Release();
  ff7rt::gi::Shutdown();
  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
