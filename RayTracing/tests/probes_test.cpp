// Offline test of stage 5's probes (src/probes.hlsl, src/probes.cpp; docs/plan.md, stage 5, "Step 2, revised after
// session 37") on Kalm's scene (tests/gi_scene.hpp: the scene, SampleGI's dispatch, the sun), the sky fitted to the bake
// first as the add-on fits it (64 frames of gi::RecordSky). Checked first, before the probes: the faces the camera sees
// of our environment (an outside each, tests/gi_reference.hlsl's Facing) are fronts by DXR's flag at least 90% of the
// time (the probes tell inside from outside by the faces their rays meet; the game winds its fronts counter-clockwise,
// docs/recon.md). Then, as the probes' brief's checks:
//   1. Against every bounce: the probes converged (every probe updated 256 times, every frame) against the reference of
//      every bounce (tests/gi_reference.hlsl, Paths: 1,024 paths a pixel at every fourth pixel each way); per 64 x 64
//      tile with light, ours over the reference within 10% at the median and 25% at the 10th and 90th percentiles; in
//      the darkest tenth of those tiles (by the reference) ours at most 1.5 times it at the median (a leak).
//   2. Steady: converged, then the add-on's schedule (a quarter of the finest probes a frame, an eighth of the others),
//      one frame's light against the frame before: relative RMS at most 2%, the 99.9th percentile at most 10%.
//   3. Every bounce counts: the probes converged with their own light left out at their hits (one bounce): in the darkest
//      tenth of the tiles ours (every bounce) nearer the reference than one bounce at the median. Reported with it: the
//      reference to 16 hits against the brief's 6 (the light past the sixth bounce), and one bounce against a reference
//      of one bounce (paths ended at their first hit): where ours is off already with one bounce, the pixels' reading
//      of the probes is; where only with every bounce, the probes' light at their rays' hits.
//   4. Scrolling: the camera moved 7.3 of the finest cells over 32 frames on the add-on's schedule: at the reference's
//      pixels the light steps at most 5% a frame (the 99th percentile of the pixels, the largest frame); then 256
//      frames on (64 updates of the finest probes, 32 of the others) the light within 2% of the converged light before
//      the move at the median.
//   6. Cost on Kalm, timestamps, reported per part on the add-on's schedule: the rays (and the rays without the probes'
//      light at their hits), the blend, the sampling.
// (Check 5, the composite's patch, is tests/composite_test.cpp's.)
// probes_test <the ten paths of tests/gi_scene.hpp> [--gbv] [--images <prefix>] [--rays <a probe's rays an update>]
//   [--lift <along the normal> <toward the camera>] (spacings: probes::Settings's normal_lift and view_lift)
//   --images: PFM pictures (linear RGB): <prefix>_probes.pfm (PreExposure x the probes' light), _one_bounce.pfm.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "compute.hpp"
#include "gi.hpp"
#include "gi_scene.hpp"
#include "kGiFacing.h"
#include "kGiPaths.h"
#include "kGiPathsLong.h"
#include "kGiPathsOne.h"
#include "probes.hpp"
#include "view_layout.h"

namespace {

double Luminance(double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }

double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}

void WritePfm(const std::string& path, uint32_t width, uint32_t height, const std::vector<float>& rgb) {
  std::ofstream f(path, std::ios::binary);
  const std::string header = "PF\n" + std::to_string(width) + " " + std::to_string(height) + "\n-1.0\n";
  f.write(header.data(), static_cast<std::streamsize>(header.size()));
  for (uint32_t y = height; y-- > 0;)
    f.write(reinterpret_cast<const char*>(rgb.data() + size_t{y} * width * 3), std::streamsize{width} * 12);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 11) {
    std::printf("usage: probes_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw> "
                "<G-buffer B raw> <composite manifest> <SampleGI manifest> <sun's DeferredLightUniforms> "
                "<dxc folder> [--gbv] [--images <prefix>]\n");
    return 2;
  }
  bool gbv = false;
  std::string images;
  uint32_t rays = ff7rt::probes::Settings{}.rays;
  float lift[2] = {ff7rt::probes::Settings{}.normal_lift, ff7rt::probes::Settings{}.view_lift};
  for (int i = 11; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--images" && i + 1 < argc) images = argv[++i];
    if (std::string(argv[i]) == "--rays" && i + 1 < argc)
      rays = std::clamp(static_cast<uint32_t>(std::atoi(argv[++i])), 1u, ff7rt::probes::kMaxRays);
    if (std::string(argv[i]) == "--lift" && i + 2 < argc) {
      lift[0] = static_cast<float>(std::atof(argv[++i]));
      lift[1] = static_cast<float>(std::atof(argv[++i]));
    }
  }
  ff7rt::test::GiScene scene;
  if (const int setup = scene.Open(argv + 1, gbv); setup != 0) return setup;
  ff7rt::test::Gpu& gpu = scene.kalm.gpu;
  ff7rt::test::Checks& check = scene.kalm.check;
  const uint32_t width = scene.width, height = scene.height;
  const size_t pixels = scene.pixels;
  ff7rt::test::DispatchHarness& sample = scene.sample;
  // The scene's inputs with our heap's depth and G-buffers (the sampling's; every pass of ours binds the heap first).
  ff7rt::gi::LightInputs in = scene.in;
  in.depth = scene.Slot(0);
  in.gbuffer_a = scene.Slot(1);
  in.gbuffer_b = scene.Slot(2);
  std::string error;

  // The sky as the add-on fits it to the bake: 64 frames of its calibration and level after SampleGI.
  uint32_t pd = 0, sd = 0, pa = 0, sa = 0, pb = 0, sb = 0, pu = 0, su = 0;
  const bool found = sample.SlotOf("srv", 3, 0, &pd, &sd) && sample.SlotOf("srv", 0, 0, &pa, &sa) &&
                     sample.SlotOf("srv", 1, 0, &pb, &sb) && sample.SlotOf("uav", 1, 0, &pu, &su) &&
                     sample.CbvAddress(1, 0) != 0;
  check(found, "SampleGI's depth, G-buffers, B or View not where they were");
  if (!found) return 1;
  ff7rt::gi::LightInputs game_in = in;
  game_in.depth = sample.SlotHandle(pd, sd);
  game_in.gbuffer_a = sample.SlotHandle(pa, sa);
  game_in.gbuffer_b = sample.SlotHandle(pb, sb);
  game_in.b = sample.SlotHandle(pu, su);
  game_in.view = sample.CbvAddress(1, 0);
  game_in.dt = 1.0f / 60;
  game_in.rays = 1;
  for (uint32_t f = 0; f < 64; ++f) {
    std::vector<uint8_t> ignored;
    game_in.frame = f;
    if (!sample.Run(sample.shader(), &ignored, &error, [&](ID3D12GraphicsCommandList* list) {
          ff7rt::gi::LightInputs block = game_in;
          ff7rt::gi::RecordSky(list, block, ff7rt::gi::LevelSettings{});
          ff7rt::gi::RecordEnd(list, block);
        })) {
      std::printf("SampleGI and the sky: %s\n", error.c_str());
      return 1;
    }
  }
  const std::vector<float> sky_words = gpu.ReadArray<float>(ff7rt::gi::LevelBuffer(), 3);
  const float sky[3] = {sky_words[0], sky_words[1], sky_words[2]};
  std::printf("the sky: %.0f %.0f %.0f nits\n", sky[0], sky[1], sky[2]);

  // The camera's world point: the View's translated world camera origin less its PreViewTranslation.
  const std::vector<uint8_t> view = ff7rt::test::ReadFile(argv[3]);
  float camera[3] = {}, pre[3] = {}, translated_camera[3] = {};
  if (view.size() >= FF7RT_VIEW_STATE_FRAME_INDEX) {
    memcpy(pre, view.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
    memcpy(translated_camera, view.data() + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, 12);
  }
  for (int a = 0; a < 3; ++a) camera[a] = translated_camera[a] - pre[a];
  std::printf("the camera: %.0f %.0f %.0f cm (world)\n", camera[0], camera[1], camera[2]);

  // The tests' passes (tests/gi_reference.hlsl): their root signature, the reference of every bounce, the faces the
  // camera sees.
  D3D12_DESCRIPTOR_RANGE1 textures = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0,
                                      D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&textures)};
  for (UINT t = 3; t <= 10; ++t) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  constexpr UINT kTestConstants = ff7rt::gi::kLightConstants + 6;
  params.push_back(ff7rt::compute::RootConstants(0, 99, kTestConstants));
  ID3D12RootSignature* test_root = ff7rt::compute::MakeRootSignature(gpu.device, params, "the paths'", &error);
  const auto pso = [&](const void* code, size_t size, const char* name) {
    return test_root == nullptr ? nullptr : ff7rt::compute::MakePipeline(gpu.device, test_root, code, size, name, &error);
  };
  ID3D12PipelineState* paths_pso = pso(kGiPaths, sizeof(kGiPaths), "the reference of every bounce");
  ID3D12PipelineState* paths_long_pso = pso(kGiPathsLong, sizeof(kGiPathsLong), "the reference to 16 hits");
  ID3D12PipelineState* paths_one_pso = pso(kGiPathsOne, sizeof(kGiPathsOne), "the reference of one bounce");
  ID3D12PipelineState* facing_pso = pso(kGiFacing, sizeof(kGiFacing), "the faces the camera sees");
  if (paths_pso == nullptr || paths_long_pso == nullptr || paths_one_pso == nullptr || facing_pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  // The tests' passes' bindings: `target` u1, after Light's constants the reference's own (the sky's colour).
  const auto bind_test = [&](ID3D12GraphicsCommandList* list, ID3D12PipelineState* state, ID3D12Resource* target,
                             const ff7rt::gi::LightInputs& li, uint32_t step, uint32_t ref_pitch, uint32_t seed) {
    list->SetDescriptorHeaps(1, &scene.heap);
    list->SetComputeRootSignature(test_root);
    list->SetPipelineState(state);
    list->SetComputeRootDescriptorTable(0, scene.Slot(0));
    const D3D12_GPU_VIRTUAL_ADDRESS views[8] = {li.tlas,         li.records,        li.uv_soup, li.masks,
                                                li.albedo_records, li.albedo_tiles, li.section_albedo, li.soup};
    for (UINT i = 0; i < 8; ++i) list->SetComputeRootShaderResourceView(1 + i, views[i]);
    list->SetComputeRootUnorderedAccessView(9, target->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(10, li.view);
    static_assert((ff7rt::gi::kLightConstants + 3) % 4 == 0, "the reference's sky_color must start a 16-byte row");
    uint32_t constants[kTestConstants] = {};
    ff7rt::gi::PackLightConstants(li, constants);
    constants[ff7rt::gi::kLightConstants] = step;
    constants[ff7rt::gi::kLightConstants + 1] = ref_pitch;
    constants[ff7rt::gi::kLightConstants + 2] = seed;
    memcpy(&constants[ff7rt::gi::kLightConstants + 3], sky, 12);
    list->SetComputeRoot32BitConstants(11, kTestConstants, constants, 0);
  };

  // The faces the camera sees, of our environment (an outside each): what DXR's front-face flag calls them, with the
  // instance mirroring or not, and where the triangle's winding normal faces the camera. The probes tell inside from
  // outside by the faces their rays meet (probes.hlsl, Trace), so the flag must call these fronts.
  {
    ID3D12Resource* faces = gpu.Uav(pixels * 16);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      bind_test(list, facing_pso, faces, in, 0, 0, 0);
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
    const std::vector<float> f = gpu.ReadArray<float>(faces, pixels * 4);
    faces->Release();
    size_t hits[2] = {}, fronts[2] = {}, wound[2] = {}, winding[2] = {};  // [mirrored]; wound: in the soup
    size_t moving_hits[2] = {}, moving_fronts[2] = {};       // characters' and props'
    for (size_t p = 0; p < pixels; ++p) {
      const int mirrored = f[p * 4 + 1] > 0 ? 1 : 0;
      if (f[p * 4 + 3] == 2) {
        ++moving_hits[mirrored];
        moving_fronts[mirrored] += f[p * 4] > 0;
        continue;
      }
      if (f[p * 4 + 3] != 1) continue;
      ++hits[mirrored];
      fronts[mirrored] += f[p * 4] > 0;
      if (f[p * 4 + 2] >= 0) {
        ++wound[mirrored];
        winding[mirrored] += f[p * 4 + 2] > 0;
      }
    }
    const auto share = [](size_t a, size_t b) { return b == 0 ? 0.0 : 100.0 * static_cast<double>(a) / b; };
    std::printf("faces the camera sees of our environment: %zu pixels on instances not mirrored, of them DXR's flag "
                "calls %.1f%% front faces, their winding normal (on the %zu the soup holds) faces the camera on "
                "%.1f%%; %zu on mirrored ones, %.1f%% (%zu, %.1f%%); of characters and props: %zu pixels not "
                "mirrored, %.1f%% fronts; %zu mirrored, %.1f%%\n",
                hits[0], share(fronts[0], hits[0]), wound[0], share(winding[0], wound[0]), hits[1],
                share(fronts[1], hits[1]), wound[1], share(winding[1], wound[1]), moving_hits[0],
                share(moving_fronts[0], moving_hits[0]), moving_hits[1], share(moving_fronts[1], moving_hits[1]));
    const size_t all = hits[0] + hits[1], front = fronts[0] + fronts[1];
    check(all >= 100000 && front >= all * 9 / 10,  // Kalm's scene holds part of the town: a quarter of the view
          "DXR's front-face flag does not call the faces the camera sees fronts (the probes' inside test)");
  }

  // The probes, every probe updatable in a frame (the convergence's), 128 rays an update.
  if (!ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
    std::printf("the probes: %s\n", error.c_str());
    return 2;
  }
  ff7rt::probes::Settings every;  // every probe every frame: the convergence
  for (uint32_t& p : every.periods) p = 1;
  every.rays = rays;
  every.normal_lift = lift[0];
  every.view_lift = lift[1];
  ff7rt::probes::Settings game_schedule = every;  // the add-on's
  for (uint32_t c = 0; c < ff7rt::probes::kCascades; ++c) game_schedule.periods[c] = ff7rt::probes::Settings{}.periods[c];
  std::printf("the probes: %u rays an update, a point lifted %.3f spacings along its normal and %.3f toward the camera\n",
              rays, lift[0], lift[1]);
  uint32_t frame = 0;
  const auto update = [&](const ff7rt::probes::Settings& s, uint32_t frames_count, const float* at) {
    for (uint32_t f = 0; f < frames_count; f += 8)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::probes::RecordBegin(list);
        for (uint32_t g = f; g < std::min(f + 8, frames_count); ++g)
          ff7rt::probes::RecordUpdate(list, in, at, frame++, s);
        ff7rt::probes::RecordEnd(list);
      });
  };
  ID3D12Resource* out = gpu.Uav(pixels * 16);
  ID3D12Resource* zeros = gpu.Upload(std::vector<uint8_t>(pixels * 16, 0));
  // The probes' light at every pixel (Out cleared first): E / pi, .w 1 where a cascade holds the point.
  const auto sample_light = [&]() {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(out, 0, zeros, 0, pixels * 16);
      ff7rt::compute::Transition(list, out, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      ff7rt::probes::RecordBegin(list);
      list->SetDescriptorHeaps(1, &scene.heap);
      ff7rt::probes::RecordSample(list, in, out->GetGPUVirtualAddress());
      ff7rt::probes::RecordEnd(list);
    });
    return gpu.ReadArray<float>(out, pixels * 4);
  };
  // The probes' share of back faces and how many are on (the state buffer), for the log.
  const auto probe_census = [&](const char* what) {
    const std::vector<uint32_t> state = gpu.ReadArray<uint32_t>(ff7rt::probes::StateBuffer(), ff7rt::probes::kProbes * 8);
    uint32_t lit[ff7rt::probes::kCascades] = {}, active[ff7rt::probes::kCascades] = {};
    double moved[ff7rt::probes::kCascades] = {};
    for (uint32_t p = 0; p < ff7rt::probes::kProbes; ++p) {
      const uint32_t c = p / ff7rt::probes::kProbesPerCascade, flags = state[p * 8 + 3];
      lit[c] += (flags & 2) != 0;
      active[c] += (flags & 3) == 3;
      float offset[3];
      memcpy(offset, &state[p * 8], 12);
      moved[c] += std::sqrt(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) > 0.01f;
    }
    std::printf("%s: probes lit %u %u %u, on (not in geometry) %u %u %u, moved off a surface %.0f %.0f %.0f (of %u a "
                "cascade)\n",
                what, lit[0], lit[1], lit[2], active[0], active[1], active[2], moved[0], moved[1], moved[2],
                ff7rt::probes::kProbesPerCascade);
  };

  // 3's half first: one bounce, converged.
  ff7rt::probes::Settings one = every;
  one.one_bounce = true;
  update(one, 256, camera);
  probe_census("one bounce, converged");
  const std::vector<float> one_light = sample_light();
  // Every bounce, converged: fresh probes (the buffers made again).
  ff7rt::probes::Shutdown();
  if (!ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
    std::printf("the probes: %s\n", error.c_str());
    return 2;
  }
  update(every, 256, camera);
  probe_census("every bounce, converged");
  const std::vector<float> light = sample_light();

  // The reference of every bounce at every fourth pixel each way: 32 dispatches of 32 paths, to the brief's 6 hits; and
  // to 16 (the light past the sixth bounce, reported).
  constexpr uint32_t kStep = 4, kRefDispatches = 32, kRefSamples = 32;
  const uint32_t ref_w = (width + kStep / 2 - 1) / kStep, ref_h = (height + kStep / 2 - 1) / kStep;
  const auto run_reference = [&](ID3D12PipelineState* state) {
    ID3D12Resource* sum = gpu.Uav(size_t{ref_w} * ref_h * 16);
    for (uint32_t d = 0; d < kRefDispatches; d += 4)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        for (uint32_t e = d; e < d + 4; ++e) {
          ff7rt::gi::LightInputs li = in;
          li.rays = kRefSamples;
          li.frame = e;
          bind_test(list, state, sum, li, kStep, ref_w, 0x9A7Bu);
          list->Dispatch((ref_w + 7) / 8, (ref_h + 7) / 8, 1);
          ff7rt::compute::UavBarrier(list);
        }
      });
    std::vector<float> values = gpu.ReadArray<float>(sum, size_t{ref_w} * ref_h * 4);
    sum->Release();
    return values;
  };
  const std::vector<float> ref = run_reference(paths_pso), ref_long = run_reference(paths_long_pso),
                           ref_one = run_reference(paths_one_pso);

  // Per 64 x 64 tile with light (the reference's pixels ours covers), ours' luminance over the reference's and the
  // reference's mean luminance (to find the darkest): one entry a tile of the view, the same tile in every run.
  struct Tile {
    bool valid = false;
    double ratio = 0, reference = 0;
  };
  const auto tiles_of = [&](const std::vector<float>& values, const std::vector<float>& reference) {
    constexpr uint32_t kTile = 64;
    const uint32_t tiles_x = (width + kTile - 1) / kTile, tiles_y = (height + kTile - 1) / kTile;
    std::vector<double> ours_tile(size_t{tiles_x} * tiles_y, 0), ref_tile(ours_tile.size(), 0);
    std::vector<uint32_t> count(ours_tile.size(), 0);
    for (uint32_t j = 0; j < ref_h; ++j)
      for (uint32_t i = 0; i < ref_w; ++i) {
        const float* r = reference.data() + (size_t{j} * ref_w + i) * 4;
        const uint32_t x = i * kStep + kStep / 2, y = j * kStep + kStep / 2;
        const float* v = values.data() + (size_t{y} * width + x) * 4;
        if (r[3] <= 0 || v[3] <= 0) continue;
        const size_t t = size_t{y / kTile} * tiles_x + x / kTile;
        ref_tile[t] += Luminance(r[0], r[1], r[2]) / r[3];
        ours_tile[t] += Luminance(v[0], v[1], v[2]) / v[3];
        ++count[t];
      }
    std::vector<Tile> tiles(ours_tile.size());
    for (size_t t = 0; t < ours_tile.size(); ++t)
      if (count[t] >= 64 && ref_tile[t] > count[t] * 1e-3)
        tiles[t] = {true, ours_tile[t] / ref_tile[t], ref_tile[t] / count[t]};
    return tiles;
  };
  const std::vector<Tile> tiles = tiles_of(light, ref), one_tiles = tiles_of(one_light, ref);
  {
    std::vector<double> ratios, references;
    for (const Tile& t : tiles)
      if (t.valid) {
        ratios.push_back(t.ratio - 1);
        references.push_back(t.reference);
      }
    const double p10 = Percentile(ratios, 0.1), median = Percentile(ratios, 0.5), p90 = Percentile(ratios, 0.9);
    // The darkest tenth of the tiles (by the reference), and there ours and one bounce over the reference (the same
    // tiles: one bounce covers the same pixels, its cascades placed alike).
    const double dark = Percentile(references, 0.1);
    std::vector<double> dark_ratios, dark_one;
    for (size_t i = 0; i < tiles.size(); ++i)
      if (tiles[i].valid && tiles[i].reference <= dark) {
        dark_ratios.push_back(tiles[i].ratio);
        if (one_tiles[i].valid) dark_one.push_back(one_tiles[i].ratio);
      }
    const double dark_median = Percentile(dark_ratios, 0.5), dark_one_median = Percentile(dark_one, 0.5);
    std::printf("1. against every bounce: in %zu tiles of 64 x 64 with light, ours over the reference minus 1 at the "
                "10th, 50th, 90th percentiles %+.3f %+.3f %+.3f; in the darkest tenth (%zu tiles) ours over the "
                "reference %.3f at the median\n",
                ratios.size(), p10, median, p90, dark_ratios.size(), dark_median);
    check(ratios.size() > 100 && std::fabs(median) <= 0.10 && std::fabs(p10) <= 0.25 && std::fabs(p90) <= 0.25,
          "the probes are off the reference of every bounce (10% at the median, 25% at the 10th or 90th percentile)");
    check(dark_median <= 1.5, "the probes leak light into the darkest tiles (more than 1.5x the reference)");
    std::printf("3. every bounce counts: in the darkest tenth, one bounce over the reference %.3f at the median, every "
                "bounce %.3f\n",
                dark_one_median, dark_median);
    check(std::fabs(dark_median - 1) < std::fabs(dark_one_median - 1),
          "every bounce is no nearer the reference than one bounce where it is darkest");
    // The light past the sixth bounce: ours over the reference to 16 hits, in every tile and the same darkest tenth.
    const std::vector<Tile> long_tiles = tiles_of(light, ref_long);
    std::vector<double> long_ratios, long_dark, extra_dark;
    for (size_t i = 0; i < long_tiles.size(); ++i) {
      if (!long_tiles[i].valid) continue;
      long_ratios.push_back(long_tiles[i].ratio);
      if (tiles[i].valid && tiles[i].reference <= dark) {
        long_dark.push_back(long_tiles[i].ratio);
        extra_dark.push_back(tiles[i].ratio / long_tiles[i].ratio);  // the 16-hit reference over the 6-hit one
      }
    }
    std::printf("  past the sixth bounce: the reference to 16 hits over the brief's 6 at the median of the darkest "
                "tenth %.3f; ours over the 16-hit reference at the median %.3f, in the darkest tenth %.3f\n",
                Percentile(extra_dark, 0.5), Percentile(long_ratios, 0.5), Percentile(long_dark, 0.5));
    // One bounce against one bounce (paths ended at their first hit): where ours is off already with one bounce, the
    // pixels' reading of the probes is (their placing, visibility, interpolation); where only with every bounce, the
    // probes' light at their rays' hits is.
    const std::vector<Tile> one_one = tiles_of(one_light, ref_one), every_one = tiles_of(light, ref_one);
    std::vector<double> oo_all, oo_dark, gain_ref_dark, gain_ours_dark;
    for (size_t i = 0; i < one_one.size(); ++i) {
      if (!one_one[i].valid) continue;
      oo_all.push_back(one_one[i].ratio);
      if (tiles[i].valid && tiles[i].reference <= dark) {
        oo_dark.push_back(one_one[i].ratio);
        gain_ref_dark.push_back(every_one[i].ratio / tiles[i].ratio);     // reference every / reference one
        gain_ours_dark.push_back(every_one[i].ratio / one_one[i].ratio);  // ours every / ours one
      }
    }
    std::printf("  one bounce against one bounce: ours over the reference at the median %.3f, in the darkest tenth "
                "%.3f; there every bounce adds %.3fx to the reference's light, %.3fx to ours\n",
                Percentile(oo_all, 0.5), Percentile(oo_dark, 0.5), Percentile(gain_ref_dark, 0.5),
                Percentile(gain_ours_dark, 0.5));
  }

  // 2. Steady: the add-on's schedule for 8 frames, the light sampled after the 7th and the 8th.
  update(game_schedule, 7, camera);
  const std::vector<float> before = sample_light();
  update(game_schedule, 1, camera);
  const std::vector<float> after = sample_light();
  {
    std::vector<double> relative;
    double sq = 0, ref_sq = 0;
    for (size_t p = 0; p < pixels; ++p) {
      if (before[p * 4 + 3] <= 0 || after[p * 4 + 3] <= 0) continue;
      const double a = Luminance(before[p * 4], before[p * 4 + 1], before[p * 4 + 2]);
      const double b = Luminance(after[p * 4], after[p * 4 + 1], after[p * 4 + 2]);
      if (!(a > 0)) continue;
      relative.push_back(std::fabs(b - a) / a);
      sq += (b - a) * (b - a);
      ref_sq += a * a;
    }
    const double rms = ref_sq > 0 ? std::sqrt(sq / ref_sq) : 0, p999 = Percentile(relative, 0.999);
    std::printf("2. steady: one frame's light against the frame before on %zu pixels: relative RMS %.4f, the 99.9th "
                "percentile %.4f\n",
                relative.size(), rms, p999);
    check(relative.size() > pixels / 2 && rms <= 0.02 && p999 <= 0.10, "the probes' light is not steady");
  }

  // 4. Scrolling: the camera moved 7.3 of the finest cells along x over 32 frames.
  {
    const std::vector<float> settled = after;
    std::vector<float> last = after;
    double worst_step = 0;
    float moving[3] = {camera[0], camera[1], camera[2]};
    for (uint32_t f = 1; f <= 32; ++f) {
      moving[0] = camera[0] + 7.3f * ff7rt::probes::kSpacing[0] * static_cast<float>(f) / 32;
      update(game_schedule, 1, moving);
      const std::vector<float> now = sample_light();
      std::vector<double> steps;
      for (uint32_t j = 0; j < ref_h; ++j)
        for (uint32_t i = 0; i < ref_w; ++i) {
          const size_t p = size_t{j * kStep + kStep / 2} * width + i * kStep + kStep / 2;
          if (last[p * 4 + 3] <= 0 || now[p * 4 + 3] <= 0) continue;
          const double a = Luminance(last[p * 4], last[p * 4 + 1], last[p * 4 + 2]);
          const double b = Luminance(now[p * 4], now[p * 4 + 1], now[p * 4 + 2]);
          if (a > 0) steps.push_back(std::fabs(b - a) / a);
        }
      worst_step = std::max(worst_step, Percentile(steps, 0.99));
      last = now;
    }
    update(game_schedule, 256, moving);  // 64 updates of the finest probes, 32 of the others
    const std::vector<float> again = sample_light();
    std::vector<double> apart;
    for (size_t p = 0; p < pixels; ++p) {
      if (settled[p * 4 + 3] <= 0 || again[p * 4 + 3] <= 0) continue;
      const double a = Luminance(settled[p * 4], settled[p * 4 + 1], settled[p * 4 + 2]);
      const double b = Luminance(again[p * 4], again[p * 4 + 1], again[p * 4 + 2]);
      if (a > 0) apart.push_back(std::fabs(b - a) / a);
    }
    const double median_apart = Percentile(apart, 0.5);
    std::printf("4. scrolling 7.3 cells over 32 frames: the light's step a frame at the 99th percentile of the "
                "reference's pixels %.4f at most; after 256 more frames %.4f off the light before the move at the "
                "median (%.4f at the 90th percentile)\n",
                worst_step, median_apart, Percentile(apart, 0.9));
    check(worst_step <= 0.05, "the light steps more than 5% a frame while the probes scroll");
    check(apart.size() > pixels / 4 && median_apart <= 0.02, "the probes scrolled in did not converge to the same light");
    probe_census("after the scroll");
  }

  // 6. Cost: the add-on's schedule's parts, the rays, the blend and the sampling (timestamps, the mean of 16 frames).
  {
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(4 * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    double part_ms[3] = {}, one_bounce_ms = 0;
    constexpr uint32_t kTimed = 16;
    ff7rt::probes::Settings one_schedule = game_schedule;
    one_schedule.one_bounce = true;
    for (uint32_t f = 0; f < kTimed; ++f) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::probes::RecordBegin(list);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        ff7rt::probes::RecordTrace(list, in, camera, frame++, one_schedule);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        ff7rt::probes::RecordEnd(list);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
      });
      const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 2);
      one_bounce_ms += static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(ticks) / kTimed;
    }
    update(game_schedule, 64, camera);  // the probes as the add-on's schedule keeps them (one bounce's rays not blended)
    for (uint32_t f = 0; f < kTimed; ++f) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::probes::RecordBegin(list);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        ff7rt::probes::RecordTrace(list, in, camera, frame++, game_schedule);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        ff7rt::probes::RecordBlend(list, in);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2);
        ff7rt::probes::RecordSample(list, in, out->GetGPUVirtualAddress());
        ff7rt::compute::UavBarrier(list);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 3);
        ff7rt::probes::RecordEnd(list);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, stamps, 0);
      });
      const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 4);
      for (int i = 0; i < 3; ++i)
        part_ms[i] += static_cast<double>(t[i + 1] - t[i]) * 1000.0 / static_cast<double>(ticks) / kTimed;
    }
    std::printf("6. cost on Kalm (the mean of %u frames, the add-on's schedule: %u probes, %u rays): the rays %.3f ms, "
                "the blend %.3f ms, the sampling (%u x %u) %.3f ms; together %.3f ms (the rays without the probes' "
                "light at their hits: %.3f ms)\n",
                kTimed, ff7rt::probes::UpdatedCount(game_schedule), ff7rt::probes::UpdatedCount(game_schedule) * rays,
                part_ms[0], part_ms[1], width, height, part_ms[2], part_ms[0] + part_ms[1] + part_ms[2], one_bounce_ms);
    queries->Release();
    stamps->Release();
  }

  if (!images.empty()) {
    for (const auto& [name, values] : {std::pair<const char*, const std::vector<float>*>{"_probes.pfm", &light},
                                       std::pair<const char*, const std::vector<float>*>{"_one_bounce.pfm", &one_light}}) {
      std::vector<float> rgb(pixels * 3, 0.0f);
      for (size_t p = 0; p < pixels; ++p)
        for (int c = 0; c < 3; ++c) rgb[p * 3 + c] = scene.pre_exposure * (*values)[p * 4 + c];
      WritePfm(images + name, width, height, rgb);
    }
  }

  for (IUnknown* r : {static_cast<IUnknown*>(out), static_cast<IUnknown*>(zeros),
                      static_cast<IUnknown*>(paths_pso), static_cast<IUnknown*>(paths_long_pso),
                      static_cast<IUnknown*>(paths_one_pso),
                      static_cast<IUnknown*>(facing_pso),
                      static_cast<IUnknown*>(test_root)})
    r->Release();
  ff7rt::probes::Shutdown();
  ff7rt::gi::Shutdown();
  scene.kalm.manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
