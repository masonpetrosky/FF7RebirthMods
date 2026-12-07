// Offline test of ray-traced local-light shadows (src/local_shadow.hlsl, src/screen_pass.cpp) on frame 9367
// (The Hold, cruise ship):
//   1. Compute form (kLocalVisibility) vs the game's LightAttenuationTexture .z (byte 0 of B8G8R8A8) for shadowed
//      spotlight EID 24204: checks low acne/false-shadowing where the game is cleanly lit away from shadows, strong
//      agreement with the game's shadows, and per-shading-model breakdown.
//   2. Soft area-light RR sampling (local_soft = 1, SourceRadius disc over 32 frames): checks majority agreement with
//      centre ray, non-zero penumbra, and spatial/temporal white-noise decorrelation (|corr| <= 0.1) for DLSS-RR.
//   3. Tier 1 game form (screen::Pass::Record, Kind::kLocal, scissored to the light's projected CullSphere): checks
//      bit-for-bit match against the compute form inside the scissor box, untouched texels outside, game draw after
//      the pass bit-for-bit identical, and Fit != 0 leaving the texture completely untouched.
//   4. Tier 2 game form (screen::Pass::RecordLocalUnshadowed, Kind::kLocalComposite): end-to-end on R16G16B16A16_FLOAT
//      SceneColor verifying zero-pixel discard, lit/shadowed RGBA additive compositing (including alpha), outside-box
//      preservation, Fit != 0 fallback preserving unshadowed light, and full game graphics state restoration.
//   --lamp <uniforms>,<attenuation> (repeatable): check 1 on more of the frame's shadowed lamps, each judged where it
//      has enough pixels (docs/plan.md, stage 3, build 38's check 1), and on all of them together; --compare-only runs
//      check 1 alone (the market's 23776: tools/run_tests.sh's local_shadow_f7739).
//   --lights <folder> (tools/rdc_lights.py's of the same frame): Tier 2's lamps and its light against the reference
//      (docs/plan.md, stage 3, build 39): the frame's unshadowed lamps in draw order; lamps::NearestPick takes the
//      nearest (the frame before's), every lamp whose sphere holds the camera among them, the same set frame after
//      frame, no lamp in and out from one frame to the next as the camera walks; then per 120 px tile the lamps' light
//      (lamps.hlsli's, unshadowed) as the game gives it, as Tier 2 gives it (its lamps through 32 of its rays each, as
//      Ray Reconstruction gathers them) and as the reference (every unshadowed lamp through --ref-samples rays to its
//      source, stopped as the GI's lamps stop): Tier 2 nearer the reference than the game at the median lit tile and
//      in the worst 10%, no tile more than 5% further (of its unshadowed light); build 38's pick (the first drawn)
//      reported beside it. With --timing, Tier 2's cost at its picked lamps.
//   Optional --image <file>: 4-panel grayscale raw image (game .z | hard RT | 32-frame soft RT | diff); with
//      --compare-only the third panel is the hard RT again.
//   Optional --detail <file>: for the diagnosis, the main lamp's rays (local_shadow.hlsl, DETAIL) and the TLAS's
//      instances: uint32 width, height, environment instances, character and prop instances, then 128 bytes a pixel
//      (the shadow ray's hit: instance index, instance ID, geometry, primitive, distance, position; a camera ray's
//      surface beyond the game's depth and its instance index; N.L; the ray's origin and whether it hit a triangle's
//      front: 1, its back: 0, no hit: 2; its 4 nearest hits: instance index << 16 | geometry, primitive, distance),
//      then 64 bytes an instance.
//   Optional --timing: GPU timestamp benchmarks (no debug layer) for Tier 1 and Tier 2 across the main light and any
//      --more-lights uniforms.
// Exit code 0 when all checks pass and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "compute.hpp"
#include "kFakeLocalAllPS.h"
#include "kFakeLocalPS.h"
#include "kLocalDiInitial.h"
#include "kLocalDiShade.h"
#include "kLocalDirect.h"
#include "kLocalReference.h"
#include "kLocalSrgbTable.h"
#include "kLocalVisibility.h"
#include "kLocalVisibilityDetail.h"
#include "kSunVS.h"
#include "kalm_scene.hpp"
#include "lamps.hpp"
#include "pixel_pass.hpp"
#include "screen_pass.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace {

using ff7rt::test::CheckPixelPass;
using ff7rt::test::FloatToHalf;
using ff7rt::test::HalfToFloat;
using ff7rt::test::PassTexture;
using ff7rt::test::PixelPassResult;

std::vector<std::string> SplitComma(const std::string& s) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, ','))
    if (!item.empty()) out.push_back(item);
  return out;
}

// A lamp's box on screen as the add-on gives it (lamps::ScreenBox, src/addon_passes.cpp's ProjectCullSphereToScissor)
// for a full-screen viewport and scissor; `edge` the camera's distance to its cull sphere (cm, negative inside it).
bool ProjectLampToScissor(const std::vector<uint8_t>& view_bytes, const ff7rt::lamps::Lamp& lamp, uint32_t width,
                          uint32_t height, D3D12_RECT* out_rect, float* edge = nullptr) {
  float m[16] = {}, pre[3] = {}, origin[3] = {};
  memcpy(m, view_bytes.data() + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP, sizeof(m));
  memcpy(pre, view_bytes.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, sizeof(pre));
  memcpy(origin, view_bytes.data() + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, sizeof(origin));
  const float camera[3] = {origin[0] - pre[0], origin[1] - pre[1], origin[2] - pre[2]};
  const float viewport[4] = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)};
  const ff7rt::lamps::Box bounds = {0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};
  ff7rt::lamps::Box box = {};
  float e = 0.0f;
  const bool on = ff7rt::lamps::ScreenBox(lamp, m, pre, camera, viewport, bounds, &box, &e);
  if (edge != nullptr) *edge = e;
  if (on) *out_rect = {box.left, box.top, box.right, box.bottom};
  return on;
}

// The add-on's Tier 2 clearance (FF7RebirthRayTracing.ini: LocalShadowsUnshadowedClearance).
constexpr float kTier2Clearance = 25.0f;

// Expected B8G8R8A8 attenuation texture after Tier 1 LocalShadowPS inside `scissor`:
// outside `scissor` untouched; inside `scissor` R=255, G=255, B=vis, A=vis.
std::vector<uint8_t> LocalExpected(const std::vector<uint8_t>& attenuation, const std::vector<uint32_t>& visibility,
                                   uint32_t width, uint32_t height, const D3D12_RECT& scissor) {
  std::vector<uint8_t> expected = attenuation;
  for (uint32_t y = 0; y < height; ++y) {
    if (static_cast<LONG>(y) < scissor.top || static_cast<LONG>(y) >= scissor.bottom) continue;
    for (uint32_t x = 0; x < width; ++x) {
      if (static_cast<LONG>(x) < scissor.left || static_cast<LONG>(x) >= scissor.right) continue;
      const size_t i = size_t{y} * width + x;
      const uint32_t v = visibility[i];
      const uint8_t vis = (v == 0 || v == 2) ? 0 : 255;
      expected[i * 4 + 0] = vis;  // B (.z)
      expected[i * 4 + 1] = 255;  // G (.y)
      expected[i * 4 + 2] = 255;  // R (.x)
      expected[i * 4 + 3] = vis;  // A (.w)
    }
  }
  return expected;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 9) {
    std::printf("usage: local_shadow_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
                "<G-buffer A raw> <G-buffer B raw> <light attenuation raw> <DeferredLightUniforms cbuffer> "
                "[--more-chains <c1,c2,...>] [--gbv] [--timing] [--image <file>] [--clearance <cm>] "
                "[--more-lights <u1,u2,...>] [--lamp <uniforms>,<attenuation>]... [--compare-only] "
                "[--lights <folder>] [--ref-samples <n>] [--lamp-images <prefix>] "
                "[--tier2 <min radius>,<max distance>,<max count>,<max screens>] "
                "[--direct <out prefix>,<first lamp's dump>,<a textured lamp's dump>,<scene colour folder>,<sun eid>,"
                "<last shadowed lamp's eid>]\n");
    return 2;
  }
  bool gbv = false, timing = false;
  std::string image, detail;
  float clearance = 0.0f;
  std::vector<std::string> more_chains, more_lights;
  std::vector<std::vector<std::string>> more_lamps;  // --lamp: uniforms, attenuation
  bool compare_only = false;
  std::string lights_dir;
  uint32_t ref_samples = 64;
  std::string lamp_images;  // --lamp-images <prefix>: the 4 lamps whose light the reference shadows most
  std::vector<std::string> direct;  // --direct: build 66's direct light & build 67's ReSTIR DI (below)
  bool di_sweep = false;            // --di-sweep: measure all ReSTIR DI forms (A, B, C, visibility reuse)
  // --tier2 <min radius cm>,<max distance cm>,<max count>,<max screens>: Tier 2's settings (the ini's
  // LocalShadowsUnshadowedMinRadius, MaxDist, MaxCount and MaxScreens), the add-on's defaults without it.
  float tier2_min_radius = 250.0f, tier2_max_dist = 10000.0f, tier2_max_screens = 8.0f;
  uint32_t tier2_max_count = 32;
  for (int i = 9; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--gbv") gbv = true;
    else if (arg == "--timing") timing = true;
    else if (arg == "--image" && i + 1 < argc) image = argv[++i];
    else if (arg == "--detail" && i + 1 < argc) detail = argv[++i];
    else if (arg == "--clearance" && i + 1 < argc) clearance = std::stof(argv[++i]);
    else if (arg == "--more-chains" && i + 1 < argc) more_chains = SplitComma(argv[++i]);
    else if (arg == "--more-lights" && i + 1 < argc) more_lights = SplitComma(argv[++i]);
    else if (arg == "--lamp" && i + 1 < argc) more_lamps.push_back(SplitComma(argv[++i]));
    else if (arg == "--compare-only") compare_only = true;
    else if (arg == "--lights" && i + 1 < argc) lights_dir = argv[++i];
    else if (arg == "--lamp-images" && i + 1 < argc) lamp_images = argv[++i];
    else if (arg == "--direct" && i + 1 < argc) direct = SplitComma(argv[++i]);
    else if (arg == "--di-sweep") di_sweep = true;
    else if (arg == "--tier2" && i + 1 < argc) {
      const std::vector<std::string> v = SplitComma(argv[++i]);
      if (v.size() == 4) {
        tier2_min_radius = std::stof(v[0]);
        tier2_max_dist = std::stof(v[1]);
        tier2_max_count = static_cast<uint32_t>(std::stoul(v[2]));
        tier2_max_screens = std::stof(v[3]);
      }
    }
    else if (arg == "--ref-samples" && i + 1 < argc)
      ref_samples = static_cast<uint32_t>(std::clamp(std::atoi(argv[++i]), 1, 1024));
  }

  ff7rt::test::KalmScene scene;
  scene.more_surveys = more_chains;
  std::string error;
  if (!scene.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error, "", !timing)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = scene.gpu;
  ff7rt::test::FakeGame& game = scene.game;
  ff7rt::test::Checks& check = scene.check;
  ff7rt::capture::Manager& manager = scene.manager;
  ff7rt::test::FakeFrames& frames = scene.frames();
  const uint32_t width = scene.width, height = scene.height;
  ID3D12Resource* const depth = frames.depth;
  ID3D12Resource* const view = frames.view;
  const std::vector<uint8_t>& view_bytes = frames.view_bytes;

  uint32_t stand_in = 0;
  const std::vector<uint8_t> gbuffer_a_raw = ff7rt::test::ReadFile(argv[5]);
  const std::vector<uint8_t> gbuffer_b_raw = ff7rt::test::ReadFile(argv[6]);
  ID3D12Resource* gbuffer_a = ff7rt::test::PixelTexture(gpu, gbuffer_a_raw, width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  ID3D12Resource* gbuffer_b = ff7rt::test::PixelTexture(gpu, gbuffer_b_raw, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  const std::vector<uint8_t> attenuation = ff7rt::test::ReadFile(argv[7]);
  const std::vector<uint8_t> light_bytes = ff7rt::test::ReadFile(argv[8]);
  if (!game.arena.Take(4, &stand_in) || gbuffer_a == nullptr || gbuffer_b == nullptr ||
      attenuation.size() < size_t{width} * height * 4 || light_bytes.size() < sizeof(ff7rt::lamps::GameUniforms)) {
    std::printf("missing inputs\n");
    return 2;
  }
  ff7rt::lamps::GameUniforms uniforms = {};
  memcpy(&uniforms, light_bytes.data(), sizeof(uniforms));
  ff7rt::lamps::Lamp lamp = {};
  if (!ff7rt::lamps::FromUniforms(uniforms, &lamp)) {
    std::printf("invalid local light uniforms\n");
    return 2;
  }

  scene.CaptureMasks();  // the environment's masked plants cut as the game cuts them (the bar's chains)
  scene.CheckWithDraws(8, true);

  // Compute root signature & PSO for kLocalVisibility (matching src/local_shadow.hlsl non-PIXEL bindings): the table
  // t0-t2 (depth, G-buffer A, B) and DirectLight's t7-t13.
  constexpr UINT kTable = 10, kDirectSlot = 3, kAttenuationSlot = 9;
  const auto data_static = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  const D3D12_DESCRIPTOR_RANGE1 ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, data_static, 0},
                                             {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 7, 7, 0, data_static, kDirectSlot}};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(ranges)};
  params[0].DescriptorTable.NumDescriptorRanges = 2;
  for (UINT i = 1; i <= 4; ++i) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i + 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(ff7rt::compute::RootConstants(0, 99, ff7rt::screen::kConstants));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));  // DETAIL's u1 / Reservoirs
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 14, 0, none));  // LampsIn
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 15, 0, none));  // LampRemap
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, none));   // History
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 0, none));   // FrameLight
  ID3D12RootSignature* root = ff7rt::compute::MakeRootSignature(gpu.device, params, "local visibility", &error);
  ID3D12PipelineState* pso =
      root != nullptr ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalVisibility, sizeof(kLocalVisibility),
                                                     "local visibility", &error)
                      : nullptr;
  ID3D12PipelineState* ref_pso =
      pso != nullptr ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalReference, sizeof(kLocalReference),
                                                    "local reference", &error)
                     : nullptr;
  ID3D12PipelineState* direct_pso =
      pso != nullptr && !direct.empty()
          ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalDirect, sizeof(kLocalDirect), "direct light", &error)
          : nullptr;
  ID3D12PipelineState* srgb_pso =
      pso != nullptr && !direct.empty()
          ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalSrgbTable, sizeof(kLocalSrgbTable), "sRGB table", &error)
          : nullptr;
  ID3D12PipelineState* di_initial_pso =
      pso != nullptr && !direct.empty()
          ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalDiInitial, sizeof(kLocalDiInitial), "DI initial", &error)
          : nullptr;
  ID3D12PipelineState* di_shade_pso =
      pso != nullptr && !direct.empty()
          ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalDiShade, sizeof(kLocalDiShade), "DI shade", &error)
          : nullptr;
  ID3D12PipelineState* detail_pso =
      pso != nullptr && !detail.empty()
          ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalVisibilityDetail, sizeof(kLocalVisibilityDetail),
                                         "local visibility (detail)", &error)
          : nullptr;
  if (root == nullptr || pso == nullptr || ref_pso == nullptr || (!detail.empty() && detail_pso == nullptr) ||
      (!direct.empty() && (direct_pso == nullptr || srgb_pso == nullptr || di_initial_pso == nullptr ||
                           di_shade_pso == nullptr))) {
    std::printf("%s\n", error.c_str());
    return 2;
  }

  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTable,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(depth, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_a, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_b, nullptr, cpu);
  // DirectLight's t7-t13 (null until --direct sets them; t13 changes from lamp to lamp between dispatches).
  const auto put = [&](UINT slot, ID3D12Resource* texture, DXGI_FORMAT format) {
    D3D12_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = format;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE at = heap->GetCPUDescriptorHandleForHeapStart();
    at.ptr += size_t{slot} * increment;
    gpu.device->CreateShaderResourceView(texture, &sd, at);
  };
  for (UINT slot = kDirectSlot; slot < kTable; ++slot) put(slot, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);

  ID3D12Resource* out = gpu.Uav(size_t{width} * height * 4);
  ID3D12Resource* hits = gpu.Uav(detail.empty() ? 256 : size_t{width} * height * 128);
  ID3D12Resource* light_cb = gpu.Upload(light_bytes);

  ff7rt::screen::Inputs local_constants;
  local_constants.kind = ff7rt::screen::Kind::kLocal;
  local_constants.normal_bias = 2.0f;
  local_constants.normal_scale = 0.002f;
  local_constants.light_bias = 1.0f;
  local_constants.hair_bias = 8.0f;
  local_constants.local_clearance = clearance;

  // One dispatch of a compute form over the view into `into`; `adjust` changes its constants after PackConstants.
  const auto dispatch = [&](ID3D12PipelineState* form, ID3D12Resource* cb, ID3D12Resource* into,
                            const std::function<void(uint32_t*)>& adjust) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      list->SetComputeRootSignature(root);
      list->SetPipelineState(form);
      list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
      list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(5, into->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
      manager.AlphaLimits(local_constants.alpha_limits);
      uint32_t constants[ff7rt::screen::kConstants];
      ff7rt::screen::PackConstants(local_constants, constants);
      constants[4] = width;
      if (adjust) adjust(constants);
      list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, constants, 0);
      list->SetComputeRootConstantBufferView(8, cb->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(9, hits->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(10, light_cb->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(11, light_cb->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(12, hits->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(13, hits->GetGPUVirtualAddress());
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
  };
  const auto trace = [&](ID3D12Resource* cb) {
    dispatch(pso, cb, out, nullptr);
    return gpu.ReadArray<uint32_t>(out, size_t{width} * height);
  };

  // What every run reports at its end (after --compare-only's check 1, or every check).
  const auto finish = [&]() {
    light_cb->Release();
    out->Release();
    hits->Release();
    if (detail_pso != nullptr) detail_pso->Release();
    if (direct_pso != nullptr) direct_pso->Release();
    if (srgb_pso != nullptr) srgb_pso->Release();
    if (di_initial_pso != nullptr) di_initial_pso->Release();
    if (di_shade_pso != nullptr) di_shade_pso->Release();
    heap->Release();
    ref_pso->Release();
    pso->Release();
    root->Release();
    gbuffer_a->Release();
    gbuffer_b->Release();
    manager.Shutdown();
    const UINT64 errors = gpu.DebugErrors();
    std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
                gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
    return check.wrong == 0 && errors == 0 ? 0 : 1;
  };

  // --- Check 1: Compute visibility (centre ray) vs game attenuation .z (byte 0 of BGRA), for every lamp given ---
  struct Agreement {
    uint64_t facing = 0, away = 0, sky = 0, outside = 0;
    uint64_t ours_shadowed = 0, both_shadowed = 0, false_shadow = 0, false_in_penumbra = 0, missed = 0;
    uint64_t clean = 0, clean_shadowed = 0;
  };
  const auto compare = [&](const std::string& name, const std::vector<uint8_t>& att, const std::vector<uint32_t>& vis) {
    constexpr int kNear = 6;
    std::vector<uint8_t> rows(size_t{width} * height, 0), near_shadow(size_t{width} * height, 0);
    for (uint32_t y = 0; y < height; ++y) {
      int count = 0;
      const auto shadowed = [&](int x) { return att[(size_t{y} * width + x) * 4 + 0] < 128 ? 1 : 0; };
      for (int x = 0; x < kNear && x < static_cast<int>(width); ++x) count += shadowed(x);
      for (int x = 0; x < static_cast<int>(width); ++x) {
        if (x + kNear < static_cast<int>(width)) count += shadowed(x + kNear);
        if (x - kNear - 1 >= 0) count -= shadowed(x - kNear - 1);
        rows[size_t{y} * width + static_cast<size_t>(x)] = count != 0;
      }
    }
    for (uint32_t x = 0; x < width; ++x) {
      int count = 0;
      for (int y = 0; y < kNear && y < static_cast<int>(height); ++y) count += rows[static_cast<size_t>(y) * width + x];
      for (int y = 0; y < static_cast<int>(height); ++y) {
        if (y + kNear < static_cast<int>(height)) count += rows[static_cast<size_t>(y + kNear) * width + x];
        if (y - kNear - 1 >= 0) count -= rows[static_cast<size_t>(y - kNear - 1) * width + x];
        near_shadow[static_cast<size_t>(y) * width + x] = count != 0;
      }
    }
    Agreement a;
    for (size_t i = 0; i < vis.size(); ++i) {
      const uint8_t game_z = att[i * 4 + 0];  // B (.z) of B8G8R8A8
      const uint32_t v = vis[i];
      if (v == 2) { ++a.away; continue; }
      if (v == 3) { ++a.sky; continue; }
      if (v == 4) { ++a.outside; continue; }
      ++a.facing;
      const bool lit = game_z >= 128;
      a.ours_shadowed += v == 0;
      a.both_shadowed += v == 0 && !lit;
      a.false_shadow += v == 0 && lit;
      a.false_in_penumbra += v == 0 && lit && game_z < 250;
      a.missed += v == 255 && !lit;
      if (game_z >= 250 && near_shadow[i] == 0) {
        ++a.clean;
        a.clean_shadowed += v == 0;
      }
    }
    const double false_rate = a.ours_shadowed ? double(a.false_shadow) / a.ours_shadowed : 0.0;
    const double clean_rate = a.clean ? double(a.clean_shadowed) / a.clean : 0.0;
    std::printf("local shadow %s (clearance %.1f cm): facing %llu (away %llu, outside %llu, sky %llu); we shadow %llu, "
                "%llu in the game's shadow too (%.2f%% lit in the game, %llu in its penumbra); game shadows we lack "
                "%llu\n  fully lit in the game away from shadows (%d px): %llu, shadowed by us %llu (%.3f%%)\n",
                name.c_str(), clearance, static_cast<unsigned long long>(a.facing),
                static_cast<unsigned long long>(a.away), static_cast<unsigned long long>(a.outside),
                static_cast<unsigned long long>(a.sky), static_cast<unsigned long long>(a.ours_shadowed),
                static_cast<unsigned long long>(a.both_shadowed), 100.0 * false_rate,
                static_cast<unsigned long long>(a.false_in_penumbra), static_cast<unsigned long long>(a.missed), kNear,
                static_cast<unsigned long long>(a.clean), static_cast<unsigned long long>(a.clean_shadowed),
                100.0 * clean_rate);
    return a;
  };
  // A lamp's rates are judged where it has the pixels to judge them by (a few of the frame's shadowed lamps light only
  // a corner of the view); a small sample at a looser bound, since one small object decides it (the market's 23776: 85
  // of its 1,127 on three hanging lanterns 60 m off, which the game's shadow map does not resolve).
  constexpr uint64_t kJudgeClean = 10000, kJudgeShadowed = 5000, kJudgeFew = 500;
  const auto judge = [&](const std::string& name, const Agreement& a) {
    if (a.clean >= kJudgeClean)
      check(a.clean_shadowed <= a.clean * 0.005, name + ": acne or fixture self-shadowing where the game is cleanly lit: " +
                                                     std::to_string(a.clean_shadowed) + " of " + std::to_string(a.clean));
    if (a.ours_shadowed >= kJudgeFew)
      check(a.false_shadow <= a.ours_shadowed * (a.ours_shadowed >= kJudgeShadowed ? 0.06 : 0.10),
            name + ": too many of our shadowed pixels are lit in the game: " + std::to_string(a.false_shadow) + " of " +
                std::to_string(a.ours_shadowed));
  };
  const auto stem = [](const std::string& path) {
    const size_t slash = path.find_last_of("/\\"), dot = path.find_last_of('.');
    return path.substr(slash == std::string::npos ? 0 : slash + 1,
                       dot == std::string::npos || (slash != std::string::npos && dot < slash) ? std::string::npos
                                                                                               : dot - slash - 1);
  };
  const std::vector<uint32_t> ours = trace(light_cb);
  const Agreement main_agreement = compare(stem(argv[8]), attenuation, ours);
  // Optional 4-panel grayscale image: game .z | hard RT | 32-frame soft RT (or the hard again) | diff.
  const auto write_image = [&](const std::vector<double>& soft_mean) {
    std::vector<uint8_t> picture(size_t{width} * 4 * height, 0);
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint8_t gz = attenuation[i * 4 + 0];
        const uint32_t v = ours[i];
        picture[size_t{y} * width * 4 + x] = gz;
        picture[size_t{y} * width * 4 + width + x] = v == 255 ? 255 : v == 0 ? 0 : v == 2 ? 40 : 128;
        picture[size_t{y} * width * 4 + 2 * width + x] =
            (v == 0 || v == 255) ? static_cast<uint8_t>(std::clamp(soft_mean[i] * 255.0 + 0.5, 0.0, 255.0))
                                 : (v == 2 ? 40 : 128);
        uint8_t diff = 128;
        if (v == 0 || v == 255) {
          const bool lit = gz >= 128;
          diff = v == 0 && lit ? 0 : v == 255 && !lit ? 200 : 255;
        }
        picture[size_t{y} * width * 4 + 3 * width + x] = diff;
      }
    }
    std::ofstream file(image, std::ios::binary);
    const uint32_t size[2] = {width * 4, height};
    file.write(reinterpret_cast<const char*>(size), 8);
    file.write(reinterpret_cast<const char*>(picture.data()), picture.size());
  };
  if (!detail.empty()) {  // the main lamp's rays and the instances of the last check's scene
    dispatch(detail_pso, light_cb, out, nullptr);
    const uint32_t environment = frames.checks.empty() ? 0 : frames.checks.back().instances;
    const uint32_t others = frames.checks.empty() ? 0 : frames.checks.back().draw_instances;
    const std::vector<uint8_t> rays = gpu.Read(hits, size_t{width} * height * 128);
    const size_t first = manager.instances_offset();
    const std::vector<uint8_t> all = gpu.Read(manager.instances(), first + size_t{environment + others} * 64);
    std::ofstream file(detail, std::ios::binary);
    const uint32_t head[4] = {width, height, environment, others};
    file.write(reinterpret_cast<const char*>(head), 16);
    file.write(reinterpret_cast<const char*>(rays.data()), static_cast<std::streamsize>(rays.size()));
    file.write(reinterpret_cast<const char*>(all.data() + first), static_cast<std::streamsize>(all.size() - first));
  }
  if (!compare_only) {  // the checks after check 1 need a lamp that lights much of the view (24204)
    check(main_agreement.ours_shadowed > 10000, "too few shadowed pixels for the main lamp");
    check(main_agreement.clean > 100000, "too few cleanly lit pixels for the main lamp");
  }
  judge(stem(argv[8]), main_agreement);
  Agreement all = main_agreement;
  for (const std::vector<std::string>& pair : more_lamps) {
    const std::vector<uint8_t> bytes = pair.size() == 2 ? ff7rt::test::ReadFile(pair[0]) : std::vector<uint8_t>();
    const std::vector<uint8_t> att = pair.size() == 2 ? ff7rt::test::ReadFile(pair[1]) : std::vector<uint8_t>();
    if (bytes.size() < sizeof(ff7rt::lamps::GameUniforms) || att.size() < size_t{width} * height * 4) {
      check(false, "--lamp needs <uniforms>,<attenuation> files");
      continue;
    }
    ID3D12Resource* cb = gpu.Upload(bytes);
    const Agreement a = compare(stem(pair[0]), att, trace(cb));
    cb->Release();
    judge(stem(pair[0]), a);
    all.ours_shadowed += a.ours_shadowed;
    all.false_shadow += a.false_shadow;
    all.clean += a.clean;
    all.clean_shadowed += a.clean_shadowed;
  }
  if (!more_lamps.empty()) {
    std::printf("local shadow, all %zu lamps: we shadow %llu, %.2f%% lit in the game; cleanly lit %llu, shadowed by us "
                "%.3f%%\n",
                more_lamps.size() + 1, static_cast<unsigned long long>(all.ours_shadowed),
                all.ours_shadowed ? 100.0 * all.false_shadow / all.ours_shadowed : 0.0,
                static_cast<unsigned long long>(all.clean),
                all.clean ? 100.0 * all.clean_shadowed / all.clean : 0.0);
    judge("all lamps", all);
  }

  // --- Build 66 (--direct): the direct light ours (src/direct_light.hlsli) against the game's light draws ---
  // Every lamp the frame draws before the sun (lights.txt's lines with the 1x1 attenuation, in order; none shadowed)
  // unshadowed, and the shadowed lamps after it (the main lamp and --lamp's) through 256 of our rays to their sources
  // (soft, stopped short as the GI's lamps) and through the game's own shadow, as DirectLight adds them up
  // (local_shadow.hlsl); the light draws' inputs from the first lamp's dump (G-buffer C, D, E, the AO, the thin-film
  // table), the light texture from a textured lamp's. The game's light is the scene colour the draws added
  // (tools/rdc_target_before.py's target_<eid>_before/after.bin) over pre-exposure. Writes <prefix>_lamps.f32 and
  // <prefix>_shadowed.f32 (4 planes of width x height rgb floats: diffuse, specular, through our rays, through the
  // game's shadow), and <prefix>_sun.f32 (the sun unshadowed, its diffuse and specular planes) for
  // tools/direct_light.py --hlsl (check 3, the HLSL against the numpy).
  if (!direct.empty()) {
    const bool given = direct.size() == 6 && !lights_dir.empty();
    check(given, "--direct needs <prefix>,<dump>,<textured dump>,<scene colour folder>,<sun eid>,<last eid> and --lights");
    if (given) {
      using ff7rt::test::DumpTexture;
      using ff7rt::test::ReadFile;
      const std::filesystem::path dump = direct[1], textured_dump = direct[2], targets = direct[3];
      const uint32_t sun_eid = static_cast<uint32_t>(std::stoul(direct[4]));
      const uint32_t last_eid = static_cast<uint32_t>(std::stoul(direct[5]));
      const size_t n = size_t{width} * height;
      const auto pixels = [&](const char* name, DXGI_FORMAT format) {
        return ff7rt::test::PixelTexture(gpu, ReadFile(DumpTexture(dump, name)), width, height, format);
      };
      ID3D12Resource* c_tex = pixels("GBufferCTexture", DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
      ID3D12Resource* d_tex = pixels("GBufferDTexture", DXGI_FORMAT_B8G8R8A8_UNORM);
      ID3D12Resource* e_tex = pixels("GBufferETexture", DXGI_FORMAT_B8G8R8A8_UNORM);
      const std::vector<uint8_t> ao_raw = ReadFile(DumpTexture(dump, "ScreenSpaceAOTexture"));
      ID3D12Resource* ao_tex =
          ao_raw.size() >= n ? ff7rt::test::UploadTexture(gpu, DXGI_FORMAT_R8_UNORM, width, height, {ao_raw}) : nullptr;
      // The tables' sizes from their dumps' JSON (the thin-film table 32 x 32, 9367's light texture 64 x 64 BC6H).
      const auto table = [&](const std::filesystem::path& bin, DXGI_FORMAT format, size_t texel_bytes) {
        std::string stem = bin.filename().string();
        stem = stem.substr(0, stem.find("_s0_"));
        const std::vector<uint8_t> info = ReadFile(bin.parent_path() / (stem + ".json"));
        const std::string json(info.begin(), info.end());
        const uint32_t w = ff7rt::test::JsonNumber(json, "width"), h = ff7rt::test::JsonNumber(json, "height");
        const std::vector<uint8_t> raw = ReadFile(bin);
        return w == 0 || raw.size() < size_t{w} * h * texel_bytes
                   ? nullptr
                   : ff7rt::test::UploadTexture(gpu, format, w, h, {raw});
      };
      ID3D12Resource* film_tex = table(DumpTexture(dump, "View_ThinFilmTableTexture"), DXGI_FORMAT_B8G8R8A8_UNORM, 4);
      ID3D12Resource* source_tex =
          table(DumpTexture(textured_dump, "DeferredLightUniforms_SourceTexture"), DXGI_FORMAT_BC6H_UF16, 1);
      ID3D12Resource* inputs[] = {c_tex, d_tex, e_tex, ao_tex, film_tex, source_tex};
      const DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM,
                                     DXGI_FORMAT_B8G8R8A8_UNORM,      DXGI_FORMAT_R8_UNORM,
                                     DXGI_FORMAT_B8G8R8A8_UNORM,      DXGI_FORMAT_BC6H_UF16};
      bool inputs_ok = true;
      for (UINT k = 0; k < 6; ++k) {
        inputs_ok = inputs_ok && inputs[k] != nullptr;
        if (inputs[k] != nullptr) put(kDirectSlot + k, inputs[k], formats[k]);
      }
      check(inputs_ok, "--direct: a light draw input missing from the dumps");

      // The GPU's sRGB decode of each byte as DirectLight reads G-buffer C (SrgbTable), for the numpy's check 3:
      // <prefix>_srgb.f32, 256 floats; and how far it is from the formula's.
      {
        std::vector<uint8_t> bytes(256 * 4);
        for (uint32_t b = 0; b < 256; ++b)
          for (uint32_t c = 0; c < 4; ++c) bytes[b * 4 + c] = static_cast<uint8_t>(c == 3 ? 255 : b);
        ID3D12Resource* ramp = ff7rt::test::UploadTexture(gpu, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 256, 1, {bytes});
        ID3D12Resource* table_out = gpu.Uav(1024);
        put(kDirectSlot, ramp, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
        dispatch(srgb_pso, light_cb, table_out, nullptr);
        put(kDirectSlot, c_tex, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
        const std::vector<float> decode = gpu.ReadArray<float>(table_out, 256);
        table_out->Release();
        ramp->Release();
        std::ofstream(direct[0] + "_srgb.f32", std::ios::binary)
            .write(reinterpret_cast<const char*>(decode.data()), 1024);
        double worst = 0.0;
        uint32_t worst_byte = 0;
        for (uint32_t b = 1; b < 256; ++b) {
          const double x = b / 255.0;
          const double exact = x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
          if (std::abs(decode[b] / exact - 1) > worst) {
            worst = std::abs(decode[b] / exact - 1);
            worst_byte = b;
          }
        }
        std::printf("direct light: the GPU's sRGB decode is the formula's within %.3f%% (byte %u farthest)\n",
                    100 * worst, worst_byte);
      }

      // The lamps drawn before the sun, and the shader of the textured lamp's draw (its dump's folder: eid_<eid>).
      struct DrawnLight {
        uint32_t eid;
        std::string shader;
      };
      std::vector<DrawnLight> before_sun;
      std::string textured_shader;
      const std::string textured_eid = textured_dump.filename().string().substr(4);
      std::ifstream txt(lights_dir + "/lights.txt");
      for (std::string line; std::getline(txt, line);) {
        if (line.empty() || !std::isdigit(static_cast<unsigned char>(line[0]))) continue;
        std::istringstream words(line);
        std::string eid, pass, view_name, shader;
        words >> eid >> pass >> view_name >> shader;
        if (eid == textured_eid) textured_shader = shader;
        if (line.find(" [1, 1] |") != std::string::npos)
          before_sun.push_back({static_cast<uint32_t>(std::stoul(eid)), shader});
      }
      check(!before_sun.empty() && !textured_shader.empty(), "--direct: no unshadowed lamps or no textured lamp found");

      // One lamp's dispatch adding into `sums` (DirectLight's constants: c[11] the rays, c[12] what it adds, c[13] the
      // rays' weight).
      constexpr uint32_t kRays = 64, kRayDispatches = 4;
      const auto add = [&](ID3D12Resource* sums, ID3D12Resource* cb, uint32_t flags, uint32_t rays, float weight,
                           uint32_t frame) {
        dispatch(direct_pso, cb, sums, [&](uint32_t* c) {
          c[8] = 3;  // soft, stopped `clearance` short of the source as the GI's lamps
          c[9] = frame;
          memcpy(c + 10, &kTier2Clearance, 4);
          c[11] = rays;
          c[12] = flags;
          memcpy(c + 13, &weight, 4);
        });
      };
      ID3D12Resource* lamps_sum = gpu.Uav(n * 64);
      ID3D12Resource* shadowed_sum = gpu.Uav(n * 64);
      uint32_t textured = 0;
      for (const DrawnLight& l : before_sun) {
        const std::vector<uint8_t> bytes = ReadFile(lights_dir + "/uniforms_e" + std::to_string(l.eid) + ".bin");
        if (bytes.size() < sizeof(ff7rt::lamps::GameUniforms)) {
          check(false, "--direct: lamp " + std::to_string(l.eid) + " has no uniforms");
          continue;
        }
        ID3D12Resource* cb = gpu.Upload(bytes);
        const bool has_texture = l.shader == textured_shader;
        textured += has_texture ? 1 : 0;
        add(lamps_sum, cb, 1u | (has_texture ? 2u : 0u), 0, 0.0f, 0);
        cb->Release();
      }
      std::vector<std::vector<std::string>> shadowed_lamps = {{argv[8], argv[7]}};
      for (const std::vector<std::string>& pair : more_lamps)
        if (pair.size() == 2) shadowed_lamps.push_back(pair);
      uint32_t frame = 7000;
      for (const std::vector<std::string>& pair : shadowed_lamps) {
        const std::vector<uint8_t> bytes = ReadFile(pair[0]), att = ReadFile(pair[1]);
        ID3D12Resource* att_tex = ff7rt::test::PixelTexture(gpu, att, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
        if (bytes.size() < sizeof(ff7rt::lamps::GameUniforms) || att_tex == nullptr) {
          check(false, "--direct: a shadowed lamp's uniforms or attenuation are missing");
          if (att_tex != nullptr) att_tex->Release();
          continue;
        }
        put(kAttenuationSlot, att_tex, DXGI_FORMAT_B8G8R8A8_UNORM);
        ID3D12Resource* cb = gpu.Upload(bytes);
        for (uint32_t k = 0; k < kRayDispatches; ++k, frame += kRays)
          add(shadowed_sum, cb, k == 0 ? 1u | 4u : 0u, kRays, 1.0f / kRayDispatches, frame);
        cb->Release();
        put(kAttenuationSlot, nullptr, DXGI_FORMAT_B8G8R8A8_UNORM);
        att_tex->Release();
      }
      // The sun, unshadowed (GameSunRadiance, for the numpy's check 3): its diffuse and specular.
      ID3D12Resource* sun_sum = gpu.Uav(n * 32);
      {
        const std::vector<uint8_t> bytes = ReadFile(lights_dir + "/uniforms_e" + std::to_string(sun_eid) + ".bin");
        check(bytes.size() >= sizeof(ff7rt::lamps::GameUniforms), "--direct: no uniforms for the sun");
        if (bytes.size() >= sizeof(ff7rt::lamps::GameUniforms)) {
          ID3D12Resource* cb = gpu.Upload(bytes);
          add(sun_sum, cb, 1u | 8u, 0, 0.0f, 0);
          cb->Release();
        }
      }
      const std::vector<float> lamps = gpu.ReadArray<float>(lamps_sum, n * 16);
      const std::vector<float> shadowed = gpu.ReadArray<float>(shadowed_sum, n * 16);
      const std::vector<float> sun = gpu.ReadArray<float>(sun_sum, n * 8);
      lamps_sum->Release();
      shadowed_sum->Release();
      sun_sum->Release();

      const auto save = [&](const std::string& path, const std::vector<float>& planes) {
        std::vector<float> rgb(planes.size() / 4 * 3);
        for (size_t i = 0; i < planes.size() / 4; ++i)
          for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = planes[i * 4 + c];
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size() * 4));
      };
      save(direct[0] + "_lamps.f32", lamps);
      save(direct[0] + "_shadowed.f32", shadowed);
      save(direct[0] + "_sun.f32", sun);

      // The game's light: the scene colour a range of draws added, over pre-exposure (rgb a pixel).
      float pre_exposure = 1.0f;
      memcpy(&pre_exposure, view_bytes.data() + FF7RT_VIEW_PRE_EXPOSURE, 4);
      const auto colour = [&](uint32_t eid, const char* when) {
        const std::vector<uint8_t> raw = ReadFile(targets / ("target_" + std::to_string(eid) + "_" + when + ".bin"));
        std::vector<double> rgb(n * 3, 0.0);
        const uint16_t* h = reinterpret_cast<const uint16_t*>(raw.data());
        if (raw.size() >= n * 8)
          for (size_t i = 0; i < n; ++i)
            for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = HalfToFloat(h[i * 4 + c]) / pre_exposure;
        check(raw.size() >= n * 8, "--direct: no scene colour " + std::to_string(eid) + " " + when);
        return rgb;
      };
      const auto lum = [](const double* c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; };
      const auto plane_lum = [&](const std::vector<float>& planes, size_t plane, size_t i) {
        const float* c = planes.data() + (plane * n + i) * 4;
        return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
      };
      // numpy's percentiles (linear between the nearest ranks) at 10, 25, 50, 75 and 90.
      const auto percentiles = [](std::vector<double> v) {
        std::sort(v.begin(), v.end());
        std::vector<double> out;
        for (const double q : {10.0, 25.0, 50.0, 75.0, 90.0}) {
          const double at = q / 100.0 * double(v.size() - 1);
          const size_t lo = static_cast<size_t>(at), hi = std::min(lo + 1, v.size() - 1);
          out.push_back(v[lo] + (v[hi] - v[lo]) * (at - double(lo)));
        }
        return out;
      };
      // Per shading model (G-buffer B's alpha & 15), the game's light over ours where ours is above the 20th
      // percentile of its lit pixels: model 1 (default lit) within `median` at the median, `quartiles` at the 25th and
      // 75th; every other model with 50 pixels or more within 5% at the median.
      const auto by_model = [&](const char* what, const std::vector<double>& game, const std::vector<double>& ours,
                                double median, double quartiles) {
        std::vector<double> lit;
        for (size_t i = 0; i < n; ++i)
          if (ours[i] > 0) lit.push_back(ours[i]);
        if (lit.empty()) {
          check(false, std::string(what) + ": no pixel lit");
          return;
        }
        const size_t k = static_cast<size_t>(0.2 * double(lit.size() - 1));
        std::nth_element(lit.begin(), lit.begin() + static_cast<std::ptrdiff_t>(k), lit.end());
        const double floor = lit[k];
        std::vector<std::vector<double>> ratios(16);
        std::vector<double> game_sum(16, 0.0), ours_sum(16, 0.0);
        for (size_t i = 0; i < n; ++i) {
          if (!(ours[i] > floor)) continue;
          const uint32_t model = gbuffer_b_raw[i * 4 + 3] & 15u;
          ratios[model].push_back(game[i] / ours[i]);
          game_sum[model] += game[i];
          ours_sum[model] += ours[i];
        }
        for (uint32_t model = 0; model < 16; ++model) {
          if (ratios[model].size() < 50) continue;
          const std::vector<double> p = percentiles(ratios[model]);
          std::printf("direct light, %s, model %u: %zu px, the game's over ours at 10/25/50/75/90%%: %.4f %.4f %.4f "
                      "%.4f %.4f; over all %.4f\n",
                      what, model, ratios[model].size(), p[0], p[1], p[2], p[3], p[4],
                      game_sum[model] / ours_sum[model]);
          const std::string name = std::string(what) + ", model " + std::to_string(model);
          if (model == 1) {
            check(std::abs(p[2] - 1) <= median, name + ": the median pixel off by more than " +
                                                    std::to_string(median * 100) + "%");
            check(std::abs(p[1] - 1) <= quartiles && std::abs(p[3] - 1) <= quartiles,
                  name + ": the 25th or 75th percentile off by more than " + std::to_string(quartiles * 100) + "%");
          } else {
            check(std::abs(p[2] - 1) <= 0.05, name + ": the median pixel off by more than 5%");
          }
        }
      };

      // Check 1 on the HLSL: the lamps before the sun, unshadowed, against the scene colour they added.
      const std::vector<double> sun_before = colour(sun_eid, "before");
      const std::vector<double> first_before = colour(before_sun.empty() ? 0 : before_sun.front().eid, "before");
      std::vector<double> game_l(n), ours_l(n);
      for (size_t i = 0; i < n; ++i) {
        double d[3];
        for (int c = 0; c < 3; ++c) d[c] = sun_before[i * 3 + c] - first_before[i * 3 + c];
        game_l[i] = lum(d);
        ours_l[i] = plane_lum(lamps, 0, i) + plane_lum(lamps, 1, i);
      }
      std::printf("direct light: %zu lamps before the sun (%u with the light texture), %zu shadowed after it, "
                  "pre-exposure %.6g\n",
                  before_sun.size(), textured, shadowed_lamps.size(), pre_exposure);
      by_model("the lamps before the sun", game_l, ours_l, 0.01, 0.03);

      // The shadowed lamps: the scene colour they added, against ours through the game's shadow (its transcription:
      // as check 1) and through our rays (check 4: per 64 px tile, the median tile within 5%).
      const std::vector<double> sun_after = colour(sun_eid, "after"), last_after = colour(last_eid, "after");
      std::vector<double> game_s(n), through_game(n), through_ours(n), unshadowed(n);
      for (size_t i = 0; i < n; ++i) {
        double d[3];
        for (int c = 0; c < 3; ++c) d[c] = last_after[i * 3 + c] - sun_after[i * 3 + c];
        game_s[i] = lum(d);
        through_game[i] = plane_lum(shadowed, 3, i);
        through_ours[i] = plane_lum(shadowed, 2, i);
        unshadowed[i] = plane_lum(shadowed, 0, i) + plane_lum(shadowed, 1, i);
      }
      by_model("the shadowed lamps through the game's shadow", game_s, through_game, 0.01, 0.03);
      constexpr uint32_t kTile = 64;
      const uint32_t tiles_x = (width + kTile - 1) / kTile, tiles_y = (height + kTile - 1) / kTile;
      std::vector<double> tile_game(size_t{tiles_x} * tiles_y, 0.0), tile_ours(tile_game), tile_free(tile_game),
          tile_their(tile_game);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
          tile_game[t] += game_s[i];
          tile_ours[t] += through_ours[i];
          tile_free[t] += unshadowed[i];
          tile_their[t] += through_game[i];
        }
      std::vector<double> lit_tiles;
      for (const double v : tile_free)
        if (v > 0) lit_tiles.push_back(v);
      if (!lit_tiles.empty()) {
        std::sort(lit_tiles.begin(), lit_tiles.end());
        const double floor = lit_tiles[lit_tiles.size() / 5];
        std::vector<double> ratio, shadow_gap;
        size_t past = 0;
        for (size_t t = 0; t < tile_free.size(); ++t) {
          if (!(tile_free[t] > floor)) continue;
          ratio.push_back(tile_ours[t] > 0 ? tile_game[t] / tile_ours[t] : 1e9);
          const double gap = std::abs(tile_game[t] - tile_ours[t]) / tile_free[t];
          shadow_gap.push_back(gap);
          past += gap > 0.05 ? 1 : 0;
        }
        const std::vector<double> p = percentiles(ratio), g = percentiles(shadow_gap);
        double game_all = 0, ours_all = 0, free_all = 0, their_all = 0;
        for (size_t t = 0; t < tile_free.size(); ++t) {
          game_all += tile_game[t];
          ours_all += tile_ours[t];
          free_all += tile_free[t];
          their_all += tile_their[t];
        }
        std::printf("direct light, the shadowed lamps through our rays (%u a pixel), %zu tiles of %u px: the game's "
                    "over ours at 10/25/50/75/90%%: %.4f %.4f %.4f %.4f %.4f; their difference over the unshadowed "
                    "light at 50/75/90%%: %.4f %.4f %.4f, %zu tiles past 5%%; over all: the game %.4f, ours through "
                    "the game's shadow %.4f, through our rays %.4f of the unshadowed\n",
                    kRays * kRayDispatches, ratio.size(), kTile, p[0], p[1], p[2], p[3], p[4], g[2], g[3], g[4], past,
                    game_all / free_all, their_all / free_all, ours_all / free_all);
        check(std::abs(p[2] - 1) <= 0.05, "direct light through our rays: the median tile off by more than 5%");
      } else {
        check(false, "direct light: the shadowed lamps light no tile");
      }

      // --- Build 67: ReSTIR DI (every kept lamp's direct light at a fixed cost, one shadow ray a pixel a frame) ---
      {
        std::vector<ff7rt::lamps::Lamp> all_lamps;
        for (const DrawnLight& l : before_sun) {
          const std::vector<uint8_t> bytes = ReadFile(lights_dir + "/uniforms_e" + std::to_string(l.eid) + ".bin");
          if (bytes.size() >= sizeof(ff7rt::lamps::GameUniforms)) {
            ff7rt::lamps::GameUniforms u = {};
            memcpy(&u, bytes.data(), sizeof(u));
            ff7rt::lamps::Lamp lp = {};
            if (ff7rt::lamps::FromUniforms(u, &lp)) all_lamps.push_back(lp);
          }
        }
        for (const std::vector<std::string>& pair : shadowed_lamps) {
          const std::vector<uint8_t> bytes = ReadFile(pair[0]);
          if (bytes.size() >= sizeof(ff7rt::lamps::GameUniforms)) {
            ff7rt::lamps::GameUniforms u = {};
            memcpy(&u, bytes.data(), sizeof(u));
            ff7rt::lamps::Lamp lp = {};
            if (ff7rt::lamps::FromUniforms(u, &lp)) all_lamps.push_back(lp);
          }
        }
        const auto lamp_to_uniforms = [](const ff7rt::lamps::Lamp& lp) {
          ff7rt::lamps::GameUniforms u = {};
          memcpy(u.position, lp.position, 12);
          u.inv_radius = lp.inv_radius;
          memcpy(u.color, lp.color, 12);
          memcpy(u.direction, lp.direction, 12);
          u.spot_angles[0] = lp.spot_cos;
          u.spot_angles[1] = lp.spot_scale;
          u.source_radius = lp.source_radius;
          return u;
        };
        const auto build_ring = [&](const std::vector<ff7rt::lamps::Lamp>& ls, ff7rt::lamps::GridStats* st) {
          std::vector<uint8_t> bytes(ls.size() * sizeof(ff7rt::lamps::Lamp));
          if (!ls.empty()) memcpy(bytes.data(), ls.data(), bytes.size());
          ff7rt::lamps::BuildGrid(ls.data(), static_cast<uint32_t>(ls.size()), &bytes, st);
          return bytes;
        };

        ff7rt::lamps::GridStats ring_stats = {};
        const std::vector<uint8_t> ring_bytes = build_ring(all_lamps, &ring_stats);
        ID3D12Resource* ring_buf = gpu.Default(ring_bytes.data(), ring_bytes.size());
        std::vector<uint32_t> id_remap(all_lamps.size());
        for (uint32_t i = 0; i < id_remap.size(); ++i) id_remap[i] = i;
        ID3D12Resource* remap_buf = gpu.Default(id_remap.data(), id_remap.size() * 4);

        // Pack all 130 rebuilt lamp CBs into one 256-byte-aligned upload buffer for the reference and 1-ray baseline.
        std::vector<uint8_t> all_cbs(all_lamps.size() * 256, 0);
        for (size_t i = 0; i < all_lamps.size(); ++i) {
          const ff7rt::lamps::GameUniforms u = lamp_to_uniforms(all_lamps[i]);
          memcpy(all_cbs.data() + i * 256, &u, sizeof(u));
        }
        ID3D12Resource* all_cbs_buf = gpu.Upload(all_cbs);

        // Reference: every ring lamp through 64 soft rays to its source (DirectLight lamp by lamp).
        constexpr uint32_t kDiRefRays = 64;
        ID3D12Resource* di_ref_sum = gpu.Uav(n * 64);
        const auto bind_common = [&](ID3D12GraphicsCommandList* list, ID3D12PipelineState* form, ID3D12Resource* out_uav,
                                     ID3D12Resource* res_uav, ID3D12Resource* hist_uav, ID3D12Resource* fl_uav,
                                     ID3D12Resource* lamps_srv, ID3D12Resource* remap_srv) {
          list->SetDescriptorHeaps(1, &heap);
          list->SetComputeRootSignature(root);
          list->SetPipelineState(form);
          list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
          list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
          list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
          list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
          list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
          list->SetComputeRootUnorderedAccessView(5, out_uav->GetGPUVirtualAddress());
          list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
          list->SetComputeRootUnorderedAccessView(9, res_uav->GetGPUVirtualAddress());
          list->SetComputeRootShaderResourceView(10, lamps_srv->GetGPUVirtualAddress());
          list->SetComputeRootShaderResourceView(11, remap_srv->GetGPUVirtualAddress());
          list->SetComputeRootUnorderedAccessView(12, hist_uav->GetGPUVirtualAddress());
          list->SetComputeRootUnorderedAccessView(13, fl_uav->GetGPUVirtualAddress());
        };
        const auto uav_barrier = [](ID3D12GraphicsCommandList* list, ID3D12Resource* res) {
          D3D12_RESOURCE_BARRIER b = {};
          b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
          b.UAV.pResource = res;
          list->ResourceBarrier(1, &b);
        };

        manager.AlphaLimits(local_constants.alpha_limits);
        uint32_t base_c[ff7rt::screen::kConstants];
        ff7rt::screen::PackConstants(local_constants, base_c);
        base_c[4] = width;
        base_c[8] = 3;  // soft, stopped clearance short of source sphere
        memcpy(base_c + 10, &kTier2Clearance, 4);

        for (size_t start = 0; start < all_lamps.size(); start += 32) {
          const size_t end = std::min(start + 32, all_lamps.size());
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            bind_common(list, direct_pso, di_ref_sum, hits, hits, hits, ring_buf, remap_buf);
            const float weight = 1.0f;
            for (size_t i = start; i < end; ++i) {
              uint32_t c[ff7rt::screen::kConstants];
              memcpy(c, base_c, sizeof(c));
              c[9] = 9000u + static_cast<uint32_t>(i) * kDiRefRays;
              c[11] = kDiRefRays;
              c[12] = 1u;  // also accumulate unshadowed diffuse + specular into planes 0 & 1
              memcpy(c + 13, &weight, 4);
              list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
              list->SetComputeRootConstantBufferView(8, all_cbs_buf->GetGPUVirtualAddress() + i * 256);
              list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
              uav_barrier(list, di_ref_sum);
            }
          });
        }
        const std::vector<float> di_ref = gpu.ReadArray<float>(di_ref_sum, n * 16);
        di_ref_sum->Release();

        std::vector<double> ref_lum(n, 0.0);
        double untinted_all = 0.0, tinted_all = 0.0;
        for (size_t i = 0; i < n; ++i) {
          ref_lum[i] = plane_lum(di_ref, 2, i);
          untinted_all += plane_lum(di_ref, 0, i) + plane_lum(di_ref, 1, i);
          tinted_all += ours_l[i] + unshadowed[i];
        }
        const double tint_share = untinted_all > 0 ? std::abs(tinted_all - untinted_all) / untinted_all : 0.0;
        std::printf("ReSTIR DI (9367, %zu lamps, grid %ux%ux%u %.0f cm, most live %u): textured tint share %.3f%% of "
                    "unshadowed light\n",
                    all_lamps.size(), ring_stats.dims[0], ring_stats.dims[1], ring_stats.dims[2], ring_stats.cell,
                    ring_stats.most_live, 100.0 * tint_share);

        std::vector<double> di_tile_ref(size_t{tiles_x} * tiles_y, 0.0);
        std::vector<uint32_t> tile_px(size_t{tiles_x} * tiles_y, 0);
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
            di_tile_ref[t] += ref_lum[i];
            ++tile_px[t];
          }
        std::vector<double> di_lit_tiles;
        for (const double v : di_tile_ref)
          if (v > 0) di_lit_tiles.push_back(v);
        std::sort(di_lit_tiles.begin(), di_lit_tiles.end());
        const double di_tile_floor = di_lit_tiles.empty() ? 0.0 : di_lit_tiles[di_lit_tiles.size() / 5];
        std::vector<uint8_t> di_lit_px(n, 0);
        std::vector<double> noise_denom(n, 0.0);
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
            if (di_tile_ref[t] > di_tile_floor && ref_lum[i] > 0) {
              di_lit_px[i] = 1;
              noise_denom[i] = std::max(ref_lum[i], 0.1 * di_tile_ref[t] / double(tile_px[t]));
            }
          }

        // Helper to compute Check 2 (noise) and Check 3 (correlation) from 32 frames of FrameLight.
        constexpr uint32_t kNoiseFrames = 32;
        const auto measure_noise = [&](const std::vector<std::vector<float>>& seq, double* p50, double* p90,
                                       double* p_mean, double* c_right, double* c_below, double* c_next) {
          std::vector<double> mean(n, 0.0), sd(n, 0.0);
          std::vector<double> rel;
          rel.reserve(n / 2);
          double rel_sum = 0.0;
          for (size_t i = 0; i < n; ++i) {
            if (!di_lit_px[i]) continue;
            double s1 = 0.0, s2 = 0.0;
            for (uint32_t f = 0; f < kNoiseFrames; ++f) {
              const double v = seq[f][i];
              s1 += v;
              s2 += v * v;
            }
            const double m = s1 / kNoiseFrames;
            const double var = std::max(0.0, (s2 - s1 * m) / (kNoiseFrames - 1));
            const double d = std::sqrt(var);
            mean[i] = m;
            sd[i] = d;
            const double r = d / noise_denom[i];
            rel.push_back(r);
            rel_sum += r;
          }
          const std::vector<double> np = rel.empty() ? std::vector<double>(5, 0.0) : percentiles(rel);
          *p50 = np[2];
          *p90 = np[4];
          *p_mean = rel.empty() ? 0.0 : rel_sum / double(rel.size());
          const auto corr = [&](int dx, int dy, int df) {
            double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0, cnt = 0;
            for (uint32_t f = 0; f + df < kNoiseFrames; ++f)
              for (uint32_t y = 0; y + dy < height; ++y)
                for (uint32_t x = 0; x + dx < width; ++x) {
                  const size_t a_at = size_t{y} * width + x, b_at = size_t{y + dy} * width + x + dx;
                  if (!di_lit_px[a_at] || !di_lit_px[b_at] || !(sd[a_at] > 1e-6) || !(sd[b_at] > 1e-6)) continue;
                  const double a = (seq[f][a_at] - mean[a_at]) / sd[a_at];
                  const double b = (seq[f + df][b_at] - mean[b_at]) / sd[b_at];
                  sa += a;
                  sb += b;
                  sab += a * b;
                  saa += a * a;
                  sbb += b * b;
                  ++cnt;
                }
            const double ca = saa - sa * sa / cnt, cb = sbb - sb * sb / cnt;
            return cnt > 1 && ca > 0 && cb > 0 ? (sab - sa * sb / cnt) / std::sqrt(ca * cb) : 0.0;
          };
          *c_right = corr(1, 0, 0);
          *c_below = corr(0, 1, 0);
          *c_next = corr(0, 0, 1);
        };

        // 1-ray-per-lamp baseline (32 frames) for Check 2.
        ID3D12Resource* fl_uav = gpu.Uav(n * 4);
        ID3D12Resource* di_out = gpu.Uav(n * 64);  // 4 planes when DirectLight runs; plane 0 for ReSTIR DI
        ID3D12Resource* di_res = gpu.Uav(n * 16);
        ID3D12Resource* di_hist = gpu.Uav(n * 16);
        std::vector<uint8_t> zero_bytes(n * 16, 0);
        ID3D12Resource* zero_uav_src = gpu.Upload(zero_bytes);
        const auto zero_buf = [&](ID3D12Resource* dst, size_t bytes) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(dst, 0, zero_uav_src, 0, bytes); });
        };

        std::vector<std::vector<float>> base_seq(kNoiseFrames);
        for (uint32_t f = 0; f < kNoiseFrames; ++f) {
          zero_buf(fl_uav, n * 4);
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            bind_common(list, direct_pso, di_out, hits, hits, fl_uav, ring_buf, remap_buf);
            const float weight = 1.0f;
            for (size_t i = 0; i < all_lamps.size(); ++i) {
              uint32_t c[ff7rt::screen::kConstants];
              memcpy(c, base_c, sizeof(c));
              c[9] = 20000u + f;
              c[11] = 1u;
              c[12] = 16u;  // write luminance into FrameLight
              memcpy(c + 13, &weight, 4);
              list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
              list->SetComputeRootConstantBufferView(8, all_cbs_buf->GetGPUVirtualAddress() + i * 256);
              list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
              uav_barrier(list, fl_uav);
            }
          });
          base_seq[f] = gpu.ReadArray<float>(fl_uav, n);
        }
        double base_p50 = 0, base_p90 = 0, base_mean = 0, base_cr = 0, base_cb = 0, base_cn = 0;
        measure_noise(base_seq, &base_p50, &base_p90, &base_mean, &base_cr, &base_cb, &base_cn);
        std::printf("ReSTIR DI baseline (1 ray/lamp, %u frames): noise 50/90%%/mean %.4f %.4f %.4f; corr right %.3f "
                    "below %.3f next %.3f\n",
                    kNoiseFrames, base_p50, base_p90, base_mean, base_cr, base_cb, base_cn);

        // Run a ReSTIR DI configuration: warmup frames, then 256 frames (last 32 read back for noise & correlation).
        constexpr uint32_t kDiAvgFrames = 256;
        const auto run_di = [&](const char* name, uint32_t di_flags, uint32_t candidates, float m_cap, float radius,
                                bool shuffle, uint32_t warmup, bool check_bounds) {
          zero_buf(di_hist, n * 16);
          zero_buf(di_out, n * 16);
          const uint32_t lamp_cnt = static_cast<uint32_t>(all_lamps.size());
          auto make_c = [&](uint32_t f, uint32_t flags_in) {
            uint32_t c[ff7rt::screen::kConstants];
            memcpy(c, base_c, sizeof(c));
            c[9] = f;
            c[15] = lamp_cnt;
            c[16] = flags_in;
            c[17] = candidates;
            memcpy(c + 18, &m_cap, 4);
            memcpy(c + 19, &radius, 4);
            return std::vector<uint32_t>(c, c + ff7rt::screen::kConstants);
          };

          std::vector<uint32_t> prev_to_orig(lamp_cnt);
          for (uint32_t i = 0; i < lamp_cnt; ++i) prev_to_orig[i] = i;
          std::vector<std::vector<float>> seq(kNoiseFrames);

          const auto run_range = [&](uint32_t f_begin, uint32_t f_end, bool record_seq, uint32_t seq_base) {
            if (!shuffle) {
              const uint32_t step = record_seq ? 1u : 16u;
              for (uint32_t f0 = f_begin; f0 < f_end; f0 += step) {
                const uint32_t f1 = std::min(f0 + step, f_end);
                gpu.Run([&](ID3D12GraphicsCommandList* list) {
                  for (uint32_t f = f0; f < f1; ++f) {
                    const std::vector<uint32_t> c = make_c(f, di_flags);
                    bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, ring_buf, remap_buf);
                    list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c.data(), 0);
                    list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
                    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                    uav_barrier(list, di_res);
                    list->SetPipelineState(di_shade_pso);
                    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                    uav_barrier(list, di_hist);
                    uav_barrier(list, di_out);
                    uav_barrier(list, fl_uav);
                  }
                });
                if (record_seq) seq[f0 - seq_base] = gpu.ReadArray<float>(fl_uav, n);
              }
            } else {
              for (uint32_t f = f_begin; f < f_end; ++f) {
                // Deterministic Fisher-Yates shuffle of all_lamps each frame + LampRemap from last frame's order.
                std::vector<uint32_t> perm(lamp_cnt);
                for (uint32_t i = 0; i < lamp_cnt; ++i) perm[i] = i;
                uint32_t s = f * 0x9E3779B1u ^ 0x517CC1B7u;
                for (uint32_t i = lamp_cnt - 1; i > 0; --i) {
                  s ^= s << 13;
                  s ^= s >> 17;
                  s ^= s << 5;
                  std::swap(perm[i], perm[s % (i + 1)]);
                }
                std::vector<uint32_t> orig_to_cur(lamp_cnt);
                std::vector<ff7rt::lamps::Lamp> shuf(lamp_cnt);
                for (uint32_t i = 0; i < lamp_cnt; ++i) {
                  orig_to_cur[perm[i]] = i;
                  shuf[i] = all_lamps[perm[i]];
                }
                std::vector<uint32_t> remap(lamp_cnt);
                for (uint32_t old_i = 0; old_i < lamp_cnt; ++old_i) remap[old_i] = orig_to_cur[prev_to_orig[old_i]];
                prev_to_orig = perm;

                const std::vector<uint8_t> sb = build_ring(shuf, nullptr);
                ID3D12Resource* s_ring = gpu.Upload(sb);
                ID3D12Resource* s_remap = gpu.Upload(remap);
                const std::vector<uint32_t> c = make_c(f, di_flags | 4u);  // kDiRemap
                gpu.Run([&](ID3D12GraphicsCommandList* list) {
                  bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, s_ring, s_remap);
                  list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c.data(), 0);
                  list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
                  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                  uav_barrier(list, di_res);
                  list->SetPipelineState(di_shade_pso);
                  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                  uav_barrier(list, di_hist);
                });
                s_ring->Release();
                s_remap->Release();
                if (record_seq) seq[f - seq_base] = gpu.ReadArray<float>(fl_uav, n);
              }
            }
          };

          const uint32_t f_base = 30000u;
          if (warmup > 0) {
            run_range(f_base, f_base + warmup, false, 0);
            zero_buf(di_out, n * 16);
          }
          const uint32_t f_start = f_base + warmup;
          const uint32_t f_noise = f_start + kDiAvgFrames - kNoiseFrames;
          run_range(f_start, f_noise, false, 0);
          run_range(f_noise, f_start + kDiAvgFrames, true, f_noise);

          const std::vector<float> accum = gpu.ReadArray<float>(di_out, n * 4);
          std::vector<double> tile_di(size_t{tiles_x} * tiles_y, 0.0);
          for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
              const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
              const float* p = accum.data() + i * 4;
              tile_di[t] += (0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) / double(kDiAvgFrames);
            }
          std::vector<double> ratios;
          double sum_di = 0.0, sum_ref = 0.0;
          for (size_t t = 0; t < di_tile_ref.size(); ++t) {
            sum_di += tile_di[t];
            sum_ref += di_tile_ref[t];
            if (di_tile_ref[t] > di_tile_floor) ratios.push_back(tile_di[t] / di_tile_ref[t]);
          }
          const std::vector<double> rp = ratios.empty() ? std::vector<double>(5, 0.0) : percentiles(ratios);
          const double overall = sum_ref > 0 ? sum_di / sum_ref : 0.0;
          double np50 = 0, np90 = 0, nmean = 0, cr = 0, cb = 0, cn = 0;
          measure_noise(seq, &np50, &np90, &nmean, &cr, &cb, &cn);
          std::printf("ReSTIR DI [%s]: %u-frame tiles 10/25/50/75/90%% %.4f %.4f %.4f %.4f %.4f, view %.4f; "
                      "noise 50/90%%/mean %.4f %.4f %.4f; corr right %.3f below %.3f next %.3f\n",
                      name, kDiAvgFrames, rp[0], rp[1], rp[2], rp[3], rp[4], overall, np50, np90, nmean, cr, cb, cn);
          if (check_bounds) {
            const std::string tag = std::string("ReSTIR DI [") + name + "]";
            check(std::abs(rp[2] - 1.0) <= 0.02, tag + ": median tile off by more than 2%");
            check(std::abs(rp[0] - 1.0) <= 0.05 && std::abs(rp[4] - 1.0) <= 0.05,
                  tag + ": 10th or 90th tile off by more than 5%");
            check(std::abs(overall - 1.0) <= 0.01, tag + ": view total off by more than 1%");
            check(np50 <= 0.10 && np90 <= 0.50, tag + ": noise exceeds 0.10 median or 0.50 at 90th");
            if (!shuffle)
              check(std::abs(cr) <= 0.1 && std::abs(cb) <= 0.1 && std::abs(cn) <= 0.1,
                    tag + ": noise correlation exceeds 0.1");
          }
        };

        if (di_sweep) {
          run_di("A: RIS 8", 0u, 8u, 0.0f, 16.0f, false, 0u, false);
          run_di("B: +temporal perm M20", 1u, 8u, 20.0f, 16.0f, false, 32u, false);
          run_di("B+vis: +visibility reuse", 1u | 8u, 8u, 20.0f, 16.0f, false, 32u, false);
          run_di("C1: +1 spatial r16", 1u | (1u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
          run_di("C2: +2 spatial r16", 1u | (2u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
          run_di("C1+vis: +1 spatial +vis", 1u | 8u | (1u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
          run_di("C2+vis: +2 spatial +vis", 1u | 8u | (2u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
        } else {
          // Default form (updated after sweep): form B (temporal permuted M20) + shuffled check.
          run_di("B: temporal perm M20", 1u, 8u, 20.0f, 16.0f, false, 32u, true);
          run_di("B: shuffled lamps", 1u, 8u, 20.0f, 16.0f, true, 32u, true);
        }

        // Check 4 (--timing): GPU time on 9367's 130 lamps (<= 1.0 ms) and the 520-lamp crowd (<= 1.2x).
        if (timing) {
          std::vector<ff7rt::lamps::Lamp> crowd;
          crowd.reserve(all_lamps.size() * 4);
          for (int copy = 0; copy < 4; ++copy) {
            for (ff7rt::lamps::Lamp lp : all_lamps) {
              lp.inv_radius *= 0.5f;  // twice as large
              crowd.push_back(lp);
            }
          }
          ff7rt::lamps::GridStats crowd_stats = {};
          const std::vector<uint8_t> crowd_bytes = build_ring(crowd, &crowd_stats);
          ID3D12Resource* crowd_buf = gpu.Default(crowd_bytes.data(), crowd_bytes.size());

          UINT64 freq = 0;
          gpu.queue()->GetTimestampFrequency(&freq);
          D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 8, 0};
          ID3D12QueryHeap* qh = nullptr;
          gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&qh));
          ID3D12Resource* qrb = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 64, D3D12_RESOURCE_FLAG_NONE);

          const auto time_di = [&](ID3D12Resource* lbuf, uint32_t lcnt, uint32_t dflags, double* init_ms,
                                   double* shade_ms) {
            zero_buf(di_hist, n * 16);
            uint32_t c[ff7rt::screen::kConstants];
            memcpy(c, base_c, sizeof(c));
            c[15] = lcnt;
            c[16] = dflags;
            c[17] = 8u;
            const float mc = 20.0f, rad = 16.0f;
            memcpy(c + 18, &mc, 4);
            memcpy(c + 19, &rad, 4);
            // Warmup 32 frames.
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              for (uint32_t f = 0; f < 32; ++f) {
                c[9] = 50000u + f;
                bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, lbuf, remap_buf);
                list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
                list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
                list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                uav_barrier(list, di_res);
                list->SetPipelineState(di_shade_pso);
                list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                uav_barrier(list, di_hist);
              }
            });
            std::vector<double> t_init, t_shade, t_tot;
            for (uint32_t r = 0; r < 16; ++r) {
              c[9] = 50032u + r;
              gpu.Run([&](ID3D12GraphicsCommandList* list) {
                bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, lbuf, remap_buf);
                list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
                list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
                list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0);
                list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                uav_barrier(list, di_res);
                list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 1);
                list->SetPipelineState(di_shade_pso);
                list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 2);
                list->ResolveQueryData(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0, 3, qrb, 0);
              });
              UINT64 ts[3] = {};
              void* p = nullptr;
              qrb->Map(0, nullptr, &p);
              memcpy(ts, p, sizeof(ts));
              qrb->Unmap(0, nullptr);
              t_init.push_back(double(ts[1] - ts[0]) * 1000.0 / double(freq));
              t_shade.push_back(double(ts[2] - ts[1]) * 1000.0 / double(freq));
              t_tot.push_back(double(ts[2] - ts[0]) * 1000.0 / double(freq));
            }
            std::sort(t_init.begin(), t_init.end());
            std::sort(t_shade.begin(), t_shade.end());
            std::sort(t_tot.begin(), t_tot.end());
            *init_ms = t_init[8];
            *shade_ms = t_shade[8];
            return t_tot[8];
          };
          const auto report_time = [&](const char* label, uint32_t t_flags) {
            double i130 = 0, s130 = 0, i520 = 0, s520 = 0;
            const double ms130 = time_di(ring_buf, static_cast<uint32_t>(all_lamps.size()), t_flags, &i130, &s130);
            const double ms520 = time_di(crowd_buf, static_cast<uint32_t>(crowd.size()), t_flags, &i520, &s520);
            std::printf("ReSTIR DI timing [%s] (1920x1080, median of 16): %zu lamps %.3f ms (init %.3f + shade %.3f); "
                        "crowd %zu lamps (most live %u) %.3f ms (init %.3f + shade %.3f, %.2fx)\n",
                        label, all_lamps.size(), ms130, i130, s130, crowd.size(), crowd_stats.most_live, ms520, i520,
                        s520, ms130 > 0 ? ms520 / ms130 : 0.0);
            return std::pair<double, double>{ms130, ms520};
          };
          if (di_sweep) {
            report_time("A: RIS 8", 0u);
            report_time("B: temporal", 1u);
            report_time("C1: +1 spatial", 1u | (1u << 8));
            report_time("C2: +2 spatial", 1u | (2u << 8));
          } else {
            const auto [ms130, ms520] = report_time("B: temporal", 1u);
            check(ms130 <= 1.0, "ReSTIR DI timing: 132 lamps exceeds 1.0 ms");
            check(ms520 <= 1.0, "ReSTIR DI timing: crowd exceeds 1.0 ms");
          }
          qrb->Release();
          qh->Release();
          crowd_buf->Release();
        }

        zero_uav_src->Release();
        di_hist->Release();
        di_res->Release();
        di_out->Release();
        fl_uav->Release();
        all_cbs_buf->Release();
        remap_buf->Release();
        ring_buf->Release();
      }

      for (ID3D12Resource* r : inputs)
        if (r != nullptr) r->Release();
      for (UINT slot = kDirectSlot; slot < kTable; ++slot) put(slot, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
    }
  }

  // --- Tier 2's lamps and its light against the reference (--lights) ---
  struct DrawnLamp {
    uint32_t eid = 0;
    std::vector<uint8_t> bytes;
    ff7rt::lamps::Lamp lamp = {};
    D3D12_RECT box = {};
    float edge = 0.0f;
    bool on_screen = false, qualifies = false;
    float Screens(uint32_t w, uint32_t h) const {
      return float(box.right - box.left) * float(box.bottom - box.top) / (float(w) * float(h));
    }
  };
  std::vector<DrawnLamp> drawn;
  std::vector<size_t> picked, picked38;  // build 39's (the nearest that fit) and build 38's, indices into `drawn`
  if (!lights_dir.empty()) {
    std::ifstream txt(lights_dir + "/lights.txt");
    std::string line;
    while (std::getline(txt, line)) {
      // An unshadowed lamp: a deferred light draw whose attenuation texture is the 1x1 dummy.
      if (line.empty() || !std::isdigit(static_cast<unsigned char>(line[0])) ||
          line.find(" [1, 1] |") == std::string::npos)
        continue;
      DrawnLamp d;
      d.eid = static_cast<uint32_t>(std::stoul(line));
      d.bytes = ff7rt::test::ReadFile(lights_dir + "/uniforms_e" + std::to_string(d.eid) + ".bin");
      ff7rt::lamps::GameUniforms u = {};
      if (d.bytes.size() < sizeof(u)) continue;
      memcpy(&u, d.bytes.data(), sizeof(u));
      if (!ff7rt::lamps::FromUniforms(u, &d.lamp)) continue;
      d.on_screen = ProjectLampToScissor(view_bytes, d.lamp, width, height, &d.box, &d.edge);
      d.qualifies = d.on_screen && 1.0f / d.lamp.inv_radius >= tier2_min_radius && d.edge <= tier2_max_dist;
      drawn.push_back(std::move(d));
    }
    std::vector<size_t> qualifying;
    for (size_t i = 0; i < drawn.size(); ++i)
      if (drawn[i].qualifies) qualifying.push_back(i);
    // The nearest that fit the count and the budget (lamps::NearestPick's rule), worked out here by sorting.
    std::vector<size_t> by_edge = qualifying, nearest;
    std::stable_sort(by_edge.begin(), by_edge.end(), [&](size_t a, size_t b) { return drawn[a].edge < drawn[b].edge; });
    float budget_spent = 0.0f;
    for (size_t i : by_edge) {
      if (nearest.size() >= tier2_max_count || budget_spent + drawn[i].Screens(width, height) > tier2_max_screens) break;
      budget_spent += drawn[i].Screens(width, height);
      nearest.push_back(i);
    }

    // Build 38's: the first 16 drawn of radius at least 250 cm within 25 m.
    for (size_t i = 0; i < drawn.size() && picked38.size() < 16; ++i)
      if (drawn[i].on_screen && 1.0f / drawn[i].lamp.inv_radius >= 250.0f && drawn[i].edge <= 2500.0f)
        picked38.push_back(i);
    // Three frames of the same lamps: the first takes the first drawn, the next two the nearest.
    ff7rt::lamps::NearestPick pick;
    std::vector<std::vector<size_t>> picks(3);
    for (std::vector<size_t>& f : picks) {
      for (size_t i : qualifying)
        if (pick.Take(drawn[i].edge, drawn[i].Screens(width, height), tier2_max_count, tier2_max_screens))
          f.push_back(i);
      pick.EndFrame(tier2_max_count, tier2_max_screens);
    }
    picked = picks[1];
    const auto names = [&](const std::vector<size_t>& list) {
      std::string text;
      for (size_t i : list) {
        char item[64];
        std::snprintf(item, sizeof(item), "%s%u (%.0f)", text.empty() ? "" : ", ", drawn[i].eid, drawn[i].edge);
        text += item;
      }
      return text;
    };
    uint64_t inside = 0, inside_picked = 0, inside_38 = 0;
    for (size_t i : qualifying) {
      if (!(drawn[i].edge < 0)) continue;
      ++inside;
      inside_picked += std::count(picked.begin(), picked.end(), i) != 0;
      inside_38 += std::count(picked38.begin(), picked38.end(), i) != 0;
    }
    std::printf("Tier 2's lamps: %zu unshadowed lamps drawn, %zu qualify (radius >= %.0f cm, on screen, within %.0f "
                "cm), the nearest at most %u and %.2f screens: %zu (%.2f screens); %llu hold the camera (in build "
                "38's pick %llu, in the nearest %llu)\n  build 38's (the first 16 drawn within 25 m; eid, edge cm): "
                "%s\n  the nearest: %s\n",
                drawn.size(), qualifying.size(), tier2_min_radius, tier2_max_dist, tier2_max_count, tier2_max_screens,
                nearest.size(), budget_spent, static_cast<unsigned long long>(inside),
                static_cast<unsigned long long>(inside_38), static_cast<unsigned long long>(inside_picked),
                names(picked38).c_str(), names(picked).c_str());
    check(std::set<size_t>(picked.begin(), picked.end()) == std::set<size_t>(nearest.begin(), nearest.end()),
          "Tier 2's pick is not the nearest lamps");
    check(picks[2] == picks[1], "Tier 2's pick changed with the same lamps");
    check(inside_picked == inside, "a lamp whose sphere holds the camera was left out of Tier 2's pick");

    // The camera walked 2 cm a frame to the farthest lamp that qualifies (the lamps' edges from it, the lamps that
    // qualify fixed), half of them taken (a bound among them whatever the settings): a lamp that comes or goes stays so
    // at least the next frame.
    {
      float m[16] = {}, pre[3] = {}, origin[3] = {};
      memcpy(m, view_bytes.data() + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP, sizeof(m));
      memcpy(pre, view_bytes.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, sizeof(pre));
      memcpy(origin, view_bytes.data() + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, sizeof(origin));
      size_t far_lamp = qualifying.empty() ? 0 : qualifying[0];
      for (size_t i : qualifying)
        if (drawn[i].edge > drawn[far_lamp].edge) far_lamp = i;
      float far_centre[3] = {}, far_radius = 0.0f;
      if (!qualifying.empty()) ff7rt::lamps::CullSphere(drawn[far_lamp].lamp, far_centre, &far_radius);
      const float start[3] = {origin[0] - pre[0], origin[1] - pre[1], origin[2] - pre[2]};
      float forward[3] = {far_centre[0] - start[0], far_centre[1] - start[1], far_centre[2] - start[2]};
      const float fl = std::max(1.0f, std::sqrt(forward[0] * forward[0] + forward[1] * forward[1] +
                                                forward[2] * forward[2]));
      const int walk_frames = static_cast<int>(fl / 2.0f);
      for (float& f : forward) f /= fl;
      ff7rt::lamps::NearestPick walk;
      const uint32_t walk_count = std::max<uint32_t>(1, static_cast<uint32_t>(qualifying.size() / 2));
      std::vector<int> state(drawn.size(), 0), changed_at(drawn.size(), -10);
      uint64_t changes = 0, flickers = 0;
      for (int f = 0; f < walk_frames; ++f) {
        const float camera[3] = {start[0] + forward[0] * 2.0f * f, start[1] + forward[1] * 2.0f * f,
                                 start[2] + forward[2] * 2.0f * f};
        std::vector<int> now(drawn.size(), 0);
        for (size_t i : qualifying) {  // the boxes as in the capture's view
          float centre[3] = {}, radius = 0.0f;
          ff7rt::lamps::CullSphere(drawn[i].lamp, centre, &radius);
          const float dx = centre[0] - camera[0], dy = centre[1] - camera[1], dz = centre[2] - camera[2];
          now[i] = walk.Take(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, drawn[i].Screens(width, height),
                             walk_count, 1e9f)
                       ? 1
                       : 0;
        }
        walk.EndFrame(walk_count, 1e9f);
        if (f < 2) {  // the first frame takes the first drawn
          state = now;
          continue;
        }
        for (size_t i : qualifying) {
          if (now[i] == state[i]) continue;
          ++changes;
          if (changed_at[i] == f - 1) ++flickers;
          changed_at[i] = f;
          state[i] = now[i];
        }
      }
      std::printf("Tier 2's lamps over a %.0f m walk to the farthest (2 cm a frame, the nearest %u of %zu): %llu "
                  "lamps came or went, %llu of them back the next frame\n",
                  fl / 100.0f, walk_count, qualifying.size(), static_cast<unsigned long long>(changes),
                  static_cast<unsigned long long>(flickers));
      check(changes > 0, "the walk moved no lamp across Tier 2's bound (nothing tested)");
      check(flickers == 0, "a lamp came and went from Tier 2's pick on consecutive frames");
    }

    // Per 120 px tile, the lamps' light (lamps.hlsli's, luminance) unshadowed (the game's), through Tier 2's lamps'
    // rays (build 39's pick and build 38's) and through every lamp's (the reference).
    const size_t n = size_t{width} * height;
    constexpr uint32_t kTile = 120, kTier2Frames = 32;
    const uint32_t tiles_x = (width + kTile - 1) / kTile, tiles_y = (height + kTile - 1) / kTile;
    std::vector<double> game_t(size_t{tiles_x} * tiles_y, 0.0), ref_t(game_t), t39(game_t), t38(game_t);
    std::vector<std::pair<double, uint32_t>> leaks;  // each lamp's light the reference takes away, its eid
    ID3D12Resource* ref_out = gpu.Uav(n * 8);
    const auto rays = [&](ID3D12Resource* cb, uint32_t samples, uint32_t flags, uint32_t frame) {
      dispatch(ref_pso, cb, ref_out, [&](uint32_t* c) {
        c[8] = flags;
        c[9] = frame;
        memcpy(c + 10, &kTier2Clearance, 4);
        c[11] = samples;
      });
      return gpu.ReadArray<uint32_t>(ref_out, n * 2);
    };
    for (size_t li = 0; li < drawn.size(); ++li) {
      const DrawnLamp& d = drawn[li];
      if (!d.on_screen) continue;
      const bool in39 = std::count(picked.begin(), picked.end(), li) != 0;
      const bool in38 = std::count(picked38.begin(), picked38.end(), li) != 0;
      ID3D12Resource* cb = gpu.Upload(d.bytes);
      const std::vector<uint32_t> ref = rays(cb, ref_samples, 3, 5000);  // soft, stopped as the GI's lamps
      std::vector<uint32_t> tier2;
      if (in39 || in38) tier2 = rays(cb, kTier2Frames, 1, 9000);  // soft, Tier 2's stop
      cb->Release();
      double leak = 0.0;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t i = size_t{y} * width + x;
          float e = 0.0f;
          memcpy(&e, &ref[n + i], 4);
          if (!(e > 0.0f)) continue;
          const size_t t = size_t{y / kTile} * tiles_x + x / kTile;
          const double v_ref = double(ref[i]) / ref_samples;
          const double v_t2 = tier2.empty() ? 1.0 : double(tier2[i]) / kTier2Frames;
          game_t[t] += e;
          ref_t[t] += e * v_ref;
          t39[t] += in39 ? e * v_t2 : e;
          t38[t] += in38 ? e * v_t2 : e;
          leak += e * (1.0 - v_ref);
        }
      leaks.push_back({leak, d.eid});
    }
    // --lamp-images: the lamps whose light the reference shadows most, each <prefix>_e<eid>.f32: per pixel its
    // unshadowed light then the share of its rays that reach it (width x height floats each).
    std::sort(leaks.rbegin(), leaks.rend());
    for (size_t k = 0; !lamp_images.empty() && k < leaks.size() && k < 4; ++k) {
      size_t li = 0;
      while (li < drawn.size() && drawn[li].eid != leaks[k].second) ++li;
      ID3D12Resource* cb = gpu.Upload(drawn[li].bytes);
      const std::vector<uint32_t> ref = rays(cb, ref_samples, 3, 5000);
      cb->Release();
      std::vector<float> planes(n * 2);
      for (size_t i = 0; i < n; ++i) {
        memcpy(&planes[i], &ref[n + i], 4);
        planes[n + i] = float(ref[i]) / ref_samples;
      }
      std::ofstream file(lamp_images + "_e" + std::to_string(drawn[li].eid) + ".f32", std::ios::binary);
      file.write(reinterpret_cast<const char*>(planes.data()), static_cast<std::streamsize>(planes.size() * 4));
    }
    ref_out->Release();
    // The tiles the lamps light: at least 1% of the brightest tile's unshadowed lamp light.
    const double brightest = *std::max_element(game_t.begin(), game_t.end());
    std::vector<double> d_game, d39, d38;
    uint64_t further = 0, darker = 0;
    double worst_further = 0.0;
    for (size_t t = 0; t < game_t.size(); ++t) {
      if (!(game_t[t] >= 0.01 * brightest)) continue;
      const double g = std::fabs(game_t[t] - ref_t[t]) / game_t[t], a = std::fabs(t39[t] - ref_t[t]) / game_t[t];
      d_game.push_back(g);
      d39.push_back(a);
      d38.push_back(std::fabs(t38[t] - ref_t[t]) / game_t[t]);
      further += a - g > 0.05;
      worst_further = std::max(worst_further, a - g);
      darker += (ref_t[t] - t39[t]) / game_t[t] > 0.05;
    }
    const auto at = [](std::vector<double> v, double q) {
      std::sort(v.begin(), v.end());
      return v.empty() ? 0.0 : v[std::min(v.size() - 1, static_cast<size_t>(q * v.size()))];
    };
    double leak_all = 0.0;
    for (const auto& l : leaks) leak_all += l.first;
    std::string top;
    for (size_t k = 0; k < leaks.size() && k < 6; ++k) {
      size_t li = 0;
      while (li < drawn.size() && drawn[li].eid != leaks[k].second) ++li;
      char item[96];
      std::snprintf(item, sizeof(item), "%s%u %.0f%%%s", k ? ", " : "", leaks[k].second,
                    leak_all > 0 ? 100.0 * leaks[k].first / leak_all : 0.0,
                    std::count(picked.begin(), picked.end(), li) ? " (picked)" : "");
      top += item;
    }
    std::printf("Tier 2 against the reference (%u rays a lamp, every lamp; Tier 2 %u rays each), %zu lit tiles of %u "
                "px, the distance from the reference over the unshadowed light: the game median %.3f, worst 10%% %.3f; "
                "build 39 %.3f, %.3f; build 38 %.3f, %.3f; build 39 further than the game by over 0.05 on %llu tiles "
                "(the most %.3f), darker than the reference by over 0.05 on %llu\n  the light the shadows take, by "
                "lamp: %s\n",
                ref_samples, kTier2Frames, d_game.size(), kTile, at(d_game, 0.5), at(d_game, 0.9), at(d39, 0.5),
                at(d39, 0.9), at(d38, 0.5), at(d38, 0.9), static_cast<unsigned long long>(further), worst_further,
                static_cast<unsigned long long>(darker), top.c_str());
    check(d_game.size() >= 20, "too few lamp-lit tiles for Tier 2's comparison");
    check(at(d39, 0.5) < at(d_game, 0.5) && at(d39, 0.9) < at(d_game, 0.9),
          "Tier 2 is not nearer the reference than the game's unshadowed lamps");
    check(further == 0, "Tier 2 is further from the reference than the game on " + std::to_string(further) + " tiles");
  }

  if (compare_only) {
    if (!image.empty()) {
      std::vector<double> hard(ours.size());
      for (size_t i = 0; i < ours.size(); ++i) hard[i] = ours[i] == 255 ? 1.0 : 0.0;
      write_image(hard);
    }
    return finish();
  }

  // --- Check 2: Soft area-light RR sampling (SourceRadius disc, 32 frames) ---
  const size_t n = size_t{width} * height;
  std::vector<double> soft_mean(n, 0.0);
  {
    constexpr uint32_t kFrames = 32;
    local_constants.local_soft = true;
    std::vector<std::vector<uint8_t>> disc_frames;
    disc_frames.reserve(kFrames);
    for (uint32_t f = 0; f < kFrames; ++f) {
      local_constants.local_frame = 900 + f;
      const std::vector<uint32_t> v = trace(light_cb);
      std::vector<uint8_t> lit(n, 0);
      for (size_t i = 0; i < n; ++i) {
        lit[i] = v[i] == 255;
        soft_mean[i] += lit[i] / static_cast<double>(kFrames);
      }
      disc_frames.push_back(std::move(lit));
    }
    local_constants.local_soft = false;
    local_constants.local_frame = 0;
    size_t rays = 0, agree = 0, penumbra = 0;
    std::vector<uint8_t> soft(n, 0);
    for (size_t i = 0; i < n; ++i) {
      if (ours[i] != 255 && ours[i] != 0) continue;
      ++rays;
      agree += (soft_mean[i] > 0.5) == (ours[i] == 255);
      soft[i] = soft_mean[i] > 0.0 && soft_mean[i] < 1.0;
      penumbra += soft[i];
    }
    const auto corr = [&](int dx, int dy, int df) {
      double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0, count = 0;
      for (size_t f = 0; f + df < disc_frames.size(); ++f)
        for (uint32_t y = 0; y + dy < height; ++y)
          for (uint32_t x = 0; x + dx < width; ++x) {
            const size_t a_at = size_t{y} * width + x, b_at = size_t{y + dy} * width + x + dx;
            if (!soft[a_at] || !soft[b_at]) continue;
            const double a = disc_frames[f][a_at] - soft_mean[a_at];
            const double b = disc_frames[f + df][b_at] - soft_mean[b_at];
            sa += a; sb += b; sab += a * b; saa += a * a; sbb += b * b; ++count;
          }
      const double ca = saa - sa * sa / count, cb = sbb - sb * sb / count;
      return count > 1 && ca > 0 && cb > 0 ? (sab - sa * sb / count) / std::sqrt(ca * cb) : 0.0;
    };
    const double right = corr(1, 0, 0), below = corr(0, 1, 0), next = corr(0, 0, 1);
    std::printf("local soft RR form (SourceRadius %.1f cm, %u frames): majority agrees with centre ray on %.2f%% of "
                "%zu pixels; penumbra on %.2f%%; noise corr right %.3f, below %.3f, next %.3f\n",
                uniforms.source_radius, kFrames, rays ? 100.0 * agree / rays : 0.0, rays,
                rays ? 100.0 * penumbra / rays : 0.0, right, below, next);
    check(rays > 0 && agree >= rays * 0.98, "soft area-light majority disagrees too strongly with centre ray");
    check(penumbra > 5000 && penumbra < rays * 0.20,
          "soft area-light penumbra out of physical range (fixture clipping or zero softness)");
    check(std::fabs(right) <= 0.1 && std::fabs(below) <= 0.1 && std::fabs(next) <= 0.1,
          "soft local shadow noise is correlated across pixels or frames");
  }

  if (!image.empty()) write_image(soft_mean);

  // --- Check 3: Tier 1 screen::Pass::Record (Kind::kLocal, scissored to projected CullSphere + Fit != 0) ---
  D3D12_RECT proj_box = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
  const bool in_view = ProjectLampToScissor(view_bytes, lamp, width, height, &proj_box);
  check(in_view, "the main lamp's projected cull sphere was culled");
  // Also exercise a strict sub-rect scissor so untouched-outside-scissor behaviour is proven bit-for-bit.
  const D3D12_RECT test_scissor = {std::max<LONG>(proj_box.left, static_cast<LONG>(width / 8)),
                                   std::max<LONG>(proj_box.top, static_cast<LONG>(height / 8)),
                                   std::min<LONG>(proj_box.right, static_cast<LONG>(width * 7 / 8)),
                                   std::min<LONG>(proj_box.bottom, static_cast<LONG>(height * 7 / 8))};
  {
    const std::vector<uint8_t> expected = LocalExpected(attenuation, ours, width, height, test_scissor);
    const PassTexture local_tex = {DXGI_FORMAT_B8G8R8A8_UNORM, 4, &attenuation, &expected};
    ff7rt::screen::Inputs in;
    in.kind = ff7rt::screen::Kind::kLocal;
    in.view = view->GetGPUVirtualAddress();
    in.light = light_cb->GetGPUVirtualAddress();
    in.tlas = manager.tlas()->GetGPUVirtualAddress();
    in.records = manager.records()->GetGPUVirtualAddress();
    in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
    in.masks = manager.masks()->GetGPUVirtualAddress();
    manager.AlphaLimits(in.alpha_limits);
    in.local_clearance = clearance;
    in.own_scissor = true;
    in.scissor = test_scissor;
    std::string why;
    const PixelPassResult r = CheckPixelPass(gpu, game.arena, stand_in, in, depth, gbuffer_a, gbuffer_b, nullptr,
                                             local_tex, width, height, &why);
    std::printf("Tier 1 pass in game form (scissor %ld,%ld..%ld,%ld): %s; texels differ %llu; game draw differs %llu\n",
                test_scissor.left, test_scissor.top, test_scissor.right, test_scissor.bottom,
                r.ran ? "ran" : why.c_str(), static_cast<unsigned long long>(r.differ),
                static_cast<unsigned long long>(r.draw_differs));
    check(r.ran, "Tier 1 pass did not run: " + why);
    check(r.differ == 0, "Tier 1 pass texels differ from compute form (or touched outside scissor)");
    check(r.draw_differs == 0, "Tier 1 pass did not restore game graphics state");

    // Fit != 0 must discard and leave attenuation 100% untouched.
    ID3D12Resource* verdict = gpu.Uav(64, 1);
    ff7rt::screen::Inputs unfit = in;
    unfit.fit = verdict->GetGPUVirtualAddress();
    const PassTexture unchanged = {DXGI_FORMAT_B8G8R8A8_UNORM, 4, &attenuation, &attenuation};
    std::string unfit_why;
    const PixelPassResult u = CheckPixelPass(gpu, game.arena, stand_in, unfit, depth, gbuffer_a, gbuffer_b, nullptr,
                                             unchanged, width, height, &unfit_why);
    verdict->Release();
    std::printf("Tier 1 pass with Fit != 0: %s; texels differ %llu\n", u.ran ? "ran" : unfit_why.c_str(),
                static_cast<unsigned long long>(u.differ));
    check(u.ran && u.differ == 0, "Tier 1 pass modified attenuation when Fit != 0");
  }

  // --- Check 4: Tier 2 screen::Pass::RecordLocalUnshadowed (end-to-end R16G16B16A16_FLOAT) ---
  {
    ID3D12Device* device = gpu.device;
    ff7rt::screen::Pass pass;
    std::string pass_err;
    check(pass.Initialize(device, &pass_err), "screen::Pass::Initialize failed: " + pass_err);

    // SceneColor (R16G16B16A16_FLOAT) initialized to exact power-of-two half4 B = (0.25, 0.50, 0.75, 0.125).
    D3D12_HEAP_PROPERTIES def_heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC sc_desc = {};
    sc_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    sc_desc.Width = width;
    sc_desc.Height = height;
    sc_desc.DepthOrArraySize = 1;
    sc_desc.MipLevels = 1;
    sc_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sc_desc.SampleDesc.Count = 1;
    sc_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* scene_color = nullptr;
    device->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &sc_desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                    nullptr, IID_PPV_ARGS(&scene_color));
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC rhd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    device->CreateDescriptorHeap(&rhd, IID_PPV_ARGS(&rtv_heap));
    const D3D12_CPU_DESCRIPTOR_HANDLE sc_rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(scene_color, nullptr, sc_rtv);

    // Fake unshadowed light draw: root constant b0 (float4 color), additive ONE/ONE onto R16G16B16A16_FLOAT.
    std::string rs_err;
    ID3D12RootSignature* fake_root = ff7rt::compute::MakeRootSignature(
        device, {ff7rt::compute::RootConstants(0, 0, 4, D3D12_SHADER_VISIBILITY_PIXEL)}, "fake local", &rs_err);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = fake_root;
    pso_desc.VS = {kSunVS, sizeof(kSunVS)};
    pso_desc.PS = {kFakeLocalPS, sizeof(kFakeLocalPS)};
    pso_desc.BlendState.RenderTarget[0].BlendEnable = TRUE;
    pso_desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    pso_desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = 0xFFFFFFFFu;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.RasterizerState.DepthClipEnable = TRUE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* fake_pso = nullptr;
    const HRESULT hr_pso = device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&fake_pso));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC all_desc = pso_desc;  // Tier 2's timing: every pixel lit
    all_desc.PS = {kFakeLocalAllPS, sizeof(kFakeLocalAllPS)};
    ID3D12PipelineState* fake_all_pso = nullptr;
    device->CreateGraphicsPipelineState(&all_desc, IID_PPV_ARGS(&fake_all_pso));
    if (fake_root == nullptr || fake_pso == nullptr) {
      std::printf("fake local pipeline failed: root=%p pso=%p hr=0x%08lx err=%s\n", static_cast<void*>(fake_root),
                  static_cast<void*>(fake_pso), static_cast<unsigned long>(hr_pso), rs_err.c_str());
      gpu.DebugErrors();
      return 2;
    }

    // Place depth/gbuffer_a/gbuffer_b SRVs in game.arena (the bound heap).
    device->CreateShaderResourceView(depth, nullptr, game.arena.Cpu(stand_in + 0));
    device->CreateShaderResourceView(gbuffer_a, nullptr, game.arena.Cpu(stand_in + 1));
    device->CreateShaderResourceView(gbuffer_b, nullptr, game.arena.Cpu(stand_in + 2));

    const float base_c[4] = {0.25f, 0.50f, 0.75f, 0.125f};
    const float light_c[4] = {0.50f, 0.25f, 0.125f, 0.375f};
    uint32_t light_c_bits[4];
    memcpy(light_c_bits, light_c, sizeof(light_c));
    const uint16_t base_h[4] = {FloatToHalf(base_c[0]), FloatToHalf(base_c[1]), FloatToHalf(base_c[2]),
                                FloatToHalf(base_c[3])};
    const uint16_t sum_h[4] = {FloatToHalf(base_c[0] + light_c[0]), FloatToHalf(base_c[1] + light_c[1]),
                               FloatToHalf(base_c[2] + light_c[2]), FloatToHalf(base_c[3] + light_c[3])};
    const D3D12_VIEWPORT full_vp = {0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT full_sc = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};

    ff7rt::screen::GameState gs;
    gs.root_signature = fake_root;
    gs.args.resize(1);
    gs.args[0] = {ff7rt::screen::GameState::RootArg::Kind::kConstants, 0,
                  {light_c_bits[0], light_c_bits[1], light_c_bits[2], light_c_bits[3]}};
    gs.pipeline = fake_pso;
    gs.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    gs.render_target_count = 1;
    gs.render_targets[0] = sc_rtv;
    gs.viewport_count = 1;
    gs.viewports[0] = full_vp;
    gs.scissor_count = 1;
    gs.scissors[0] = full_sc;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
    UINT64 total = 0;
    device->GetCopyableFootprints(&sc_desc, 0, 1, 0, &fp, nullptr, nullptr, &total);
    ID3D12Resource* readback = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, static_cast<size_t>(total), D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* fit_ok = gpu.Uav(64, 0);
    ID3D12Resource* fit_bad = gpu.Uav(64, 1);

    const D3D12_RESOURCE_STATES kShaderResource =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    const auto run_tier2 = [&](ID3D12Resource* fit_buf, bool follow_draw, bool* ok, std::string* why) {
      ff7rt::screen::Inputs in;
      in.kind = ff7rt::screen::Kind::kLocalComposite;
      in.depth = game.arena.Gpu(stand_in + 0);
      in.gbuffer_a = game.arena.Gpu(stand_in + 1);
      in.gbuffer_b = game.arena.Gpu(stand_in + 2);
      in.view = view->GetGPUVirtualAddress();
      in.light = light_cb->GetGPUVirtualAddress();
      in.tlas = manager.tlas()->GetGPUVirtualAddress();
      in.records = manager.records()->GetGPUVirtualAddress();
      in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
      in.masks = manager.masks()->GetGPUVirtualAddress();
      manager.AlphaLimits(in.alpha_limits);
      in.local_clearance = clearance;
      in.fit = fit_buf->GetGPUVirtualAddress();
      const ff7rt::screen::DrawCall draw = {false, 3, 1, 0, 0, 0};
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
          ff7rt::compute::Transition(list, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kShaderResource);
        list->ClearRenderTargetView(sc_rtv, base_c, 0, nullptr);
        list->SetDescriptorHeaps(1, &game.arena.heap);
        list->SetGraphicsRootSignature(fake_root);
        list->SetGraphicsRoot32BitConstants(0, 4, light_c_bits, 0);
        list->SetPipelineState(fake_pso);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->RSSetViewports(1, &full_vp);
        list->RSSetScissorRects(1, &full_sc);
        list->OMSetRenderTargets(1, &sc_rtv, FALSE, nullptr);
        *ok = pass.RecordLocalUnshadowed(list, in, gs, scene_color, test_scissor, draw, why);
        // Optional post-pass draw WITHOUT rebinding any graphics state (verifies RestoreGame).
        if (follow_draw) list->DrawInstanced(3, 1, 0, 0);
        for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
          ff7rt::compute::Transition(list, r, kShaderResource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ff7rt::compute::Transition(list, scene_color, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src = {scene_color, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION dst = {readback, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint = fp;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        ff7rt::compute::Transition(list, scene_color, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                   D3D12_RESOURCE_STATE_RENDER_TARGET);
      });
      std::vector<uint16_t> pixels(size_t{width} * height * 4);
      void* mapped = nullptr;
      D3D12_RANGE rr = {0, static_cast<size_t>(total)};
      const HRESULT hr_map = readback->Map(0, &rr, &mapped);
      if (FAILED(hr_map) || mapped == nullptr) {
        std::printf("readback Map failed: hr=0x%08lx removed=0x%08lx\n", static_cast<unsigned long>(hr_map),
                    static_cast<unsigned long>(device->GetDeviceRemovedReason()));
        gpu.DebugErrors();
        return pixels;
      }
      for (uint32_t y = 0; y < height; ++y)
        memcpy(pixels.data() + size_t{y} * width * 4,
               static_cast<const uint8_t*>(mapped) + size_t{y} * fp.Footprint.RowPitch, size_t{width} * 8);
      D3D12_RANGE none_r = {0, 0};
      readback->Unmap(0, &none_r);
      return pixels;
    };

    const auto eq4 = [](const uint16_t* a, const uint16_t* b) {
      return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
    };

    // 4a. Fit == 0
    bool ok = false;
    std::string why;
    const std::vector<uint16_t> out_ok = run_tier2(fit_ok, false, &ok, &why);
    uint64_t bad_outside = 0, bad_odd = 0, bad_lit = 0, bad_shadowed = 0, bad_away = 0;
    uint64_t checked_lit = 0, checked_shadowed = 0;
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint16_t* p = out_ok.data() + i * 4;
        const bool inside = static_cast<LONG>(x) >= test_scissor.left && static_cast<LONG>(x) < test_scissor.right &&
                            static_cast<LONG>(y) >= test_scissor.top && static_cast<LONG>(y) < test_scissor.bottom;
        if (!inside) {
          bad_outside += !eq4(p, base_h);
          continue;
        }
        if ((x & 1u) != 0u) {
          bad_odd += !eq4(p, base_h);
          continue;
        }
        const uint32_t v = ours[i];
        if (v == 0) {
          ++checked_shadowed;
          bad_shadowed += !eq4(p, base_h);
        } else if (v == 2) {
          // LocalCompositePS traces facing-away pixels (force_facing = true), so result is exact B or exact B + L.
          bad_away += (!eq4(p, base_h) && !eq4(p, sum_h));
        } else {
          ++checked_lit;
          bad_lit += !eq4(p, sum_h);
        }
      }
    }
    std::printf("Tier 2 RecordLocalUnshadowed (Fit == 0): %s; checked %llu lit, %llu shadowed; errors: outside %llu, "
                "zero-discard %llu, lit %llu, shadowed %llu, away-corrupt %llu\n",
                ok ? "ran" : why.c_str(), static_cast<unsigned long long>(checked_lit),
                static_cast<unsigned long long>(checked_shadowed), static_cast<unsigned long long>(bad_outside),
                static_cast<unsigned long long>(bad_odd), static_cast<unsigned long long>(bad_lit),
                static_cast<unsigned long long>(bad_shadowed), static_cast<unsigned long long>(bad_away));
    check(ok, "Tier 2 RecordLocalUnshadowed did not run: " + why);
    check(checked_lit > 10000 && checked_shadowed > 5000, "Tier 2 checked too few lit or shadowed pixels");
    check(bad_outside == 0 && bad_odd == 0 && bad_lit == 0 && bad_shadowed == 0 && bad_away == 0,
          "Tier 2 SceneColor mismatch");

    // 4b. Fit != 0 fallback (must preserve unshadowed light B + L on all even pixels inside box).
    bool ok_unfit = false;
    std::string why_unfit;
    const std::vector<uint16_t> out_unfit = run_tier2(fit_bad, false, &ok_unfit, &why_unfit);
    uint64_t bad_fallback = 0;
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint16_t* p = out_unfit.data() + i * 4;
        const bool inside = static_cast<LONG>(x) >= test_scissor.left && static_cast<LONG>(x) < test_scissor.right &&
                            static_cast<LONG>(y) >= test_scissor.top && static_cast<LONG>(y) < test_scissor.bottom;
        const uint16_t* exp = (inside && (x & 1u) == 0u) ? sum_h : base_h;
        bad_fallback += !eq4(p, exp);
      }
    }
    std::printf("Tier 2 RecordLocalUnshadowed (Fit != 0 fallback): %s; errors %llu\n",
                ok_unfit ? "ran" : why_unfit.c_str(), static_cast<unsigned long long>(bad_fallback));
    check(ok_unfit && bad_fallback == 0, "Tier 2 Fit != 0 fallback did not preserve unshadowed light");

    // 4c. Post-pass state restoration: draw directly after RecordLocalUnshadowed without rebinding anything; pixel
    // (0, 0) (outside test_scissor) must receive B + L, proving RTV, PSO, root sig, constants, topology & full scissor.
    bool ok_follow = false;
    std::string why_follow;
    const std::vector<uint16_t> out_follow = run_tier2(fit_ok, true, &ok_follow, &why_follow);
    const bool restored = ok_follow && eq4(out_follow.data(), sum_h) && eq4(out_follow.data() + 4, base_h);
    std::printf("Tier 2 post-pass game state restore: %s (pixel 0,0 = %.3f,%.3f,%.3f,%.3f)\n",
                restored ? "ok" : "FAILED", HalfToFloat(out_follow[0]), HalfToFloat(out_follow[1]),
                HalfToFloat(out_follow[2]), HalfToFloat(out_follow[3]));
    check(restored, "Tier 2 RecordLocalUnshadowed did not restore game graphics state");

    // --- Optional --timing GPU benchmark (no debug layer) ---
    if (timing) {
      UINT64 freq = 0;
      gpu.queue()->GetTimestampFrequency(&freq);
      D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 64, 0};
      ID3D12QueryHeap* qh = nullptr;
      device->CreateQueryHeap(&qd, IID_PPV_ARGS(&qh));
      ID3D12Resource* qrb = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 64 * 8, D3D12_RESOURCE_FLAG_NONE);

      // Prepare B8G8R8A8 target for Tier 1 timing.
      D3D12_RESOURCE_DESC att_desc = sc_desc;
      att_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      ID3D12Resource* att_tex = nullptr;
      device->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &att_desc, kShaderResource, nullptr,
                                      IID_PPV_ARGS(&att_tex));

      struct BenchLight {
        std::string name;
        ID3D12Resource* cb;
        D3D12_RECT box;
      };
      std::vector<BenchLight> lights;
      lights.push_back({argv[8], light_cb, proj_box});
      for (const std::string& p : more_lights) {
        const std::vector<uint8_t> b = ff7rt::test::ReadFile(p);
        if (b.size() < sizeof(ff7rt::lamps::GameUniforms)) continue;
        ff7rt::lamps::GameUniforms u = {};
        memcpy(&u, b.data(), sizeof(u));
        ff7rt::lamps::Lamp l = {};
        D3D12_RECT box = {};
        if (ff7rt::lamps::FromUniforms(u, &l) && ProjectLampToScissor(view_bytes, l, width, height, &box))
          lights.push_back({p, gpu.Upload(b), box});
      }

      const auto measure_ms = [&](const std::function<void(ID3D12GraphicsCommandList*)>& body) {
        std::vector<double> times;
        for (int it = 0; it < 18; ++it) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
              ff7rt::compute::Transition(list, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kShaderResource);
            list->SetDescriptorHeaps(1, &game.arena.heap);
            list->SetGraphicsRootSignature(fake_root);
            list->SetGraphicsRoot32BitConstants(0, 4, light_c_bits, 0);
            list->SetPipelineState(fake_pso);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->RSSetViewports(1, &full_vp);
            list->RSSetScissorRects(1, &full_sc);
            list->OMSetRenderTargets(1, &sc_rtv, FALSE, nullptr);
            list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0);
            body(list);
            list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            list->ResolveQueryData(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, qrb, 0);
            for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
              ff7rt::compute::Transition(list, r, kShaderResource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          });
          uint64_t ts[2] = {};
          void* m = nullptr;
          D3D12_RANGE rr = {0, 16};
          qrb->Map(0, &rr, &m);
          memcpy(ts, m, 16);
          D3D12_RANGE nr = {0, 0};
          qrb->Unmap(0, &nr);
          if (it >= 2) times.push_back(double(ts[1] - ts[0]) * 1000.0 / double(freq));
        }
        std::sort(times.begin(), times.end());
        return times[times.size() / 2];
      };

      ff7rt::screen::Inputs tin;
      tin.kind = ff7rt::screen::Kind::kLocal;
      tin.target = att_tex;
      tin.target_state = kShaderResource;
      tin.depth = game.arena.Gpu(stand_in + 0);
      tin.gbuffer_a = game.arena.Gpu(stand_in + 1);
      tin.gbuffer_b = game.arena.Gpu(stand_in + 2);
      tin.view = view->GetGPUVirtualAddress();
      tin.tlas = manager.tlas()->GetGPUVirtualAddress();
      tin.records = manager.records()->GetGPUVirtualAddress();
      tin.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
      tin.masks = manager.masks()->GetGPUVirtualAddress();
      manager.AlphaLimits(tin.alpha_limits);
      tin.local_soft = true;
      tin.local_frame = 100;
      tin.local_clearance = clearance;
      tin.fit = fit_ok->GetGPUVirtualAddress();
      tin.own_scissor = true;

      // Tier 1 main light
      const double t1_main = measure_ms([&](ID3D12GraphicsCommandList* list) {
        tin.light = lights[0].cb->GetGPUVirtualAddress();
        tin.scissor = lights[0].box;
        std::string w;
        pass.Record(list, tin, gs, &w);
      });
      // Tier 1 all lights combined
      const double t1_all = measure_ms([&](ID3D12GraphicsCommandList* list) {
        for (const BenchLight& bl : lights) {
          tin.light = bl.cb->GetGPUVirtualAddress();
          tin.scissor = bl.box;
          std::string w;
          pass.Record(list, tin, gs, &w);
        }
      });
      // Tier 2 main light
      const ff7rt::screen::DrawCall draw = {false, 3, 1, 0, 0, 0};
      const double t2_main = measure_ms([&](ID3D12GraphicsCommandList* list) {
        tin.kind = ff7rt::screen::Kind::kLocalComposite;
        tin.light = lights[0].cb->GetGPUVirtualAddress();
        std::string w;
        pass.RecordLocalUnshadowed(list, tin, gs, scene_color, lights[0].box, draw, &w);
      });
      std::printf("timing (1920x1080, soft RR, median of 16): Tier 1 main %.3f ms (box %ldx%ld), Tier 1 %zu lights "
                  "%.3f ms, Tier 2 main %.3f ms\n",
                  t1_main, lights[0].box.right - lights[0].box.left, lights[0].box.bottom - lights[0].box.top,
                  lights.size(), t1_all, t2_main);
      // Tier 2 at its picked lamps (--lights), each over its box: the frame's whole price of Tier 2, with the stand-in
      // draw lighting every pixel (an upper bound: every pixel within each lamp's reach traced).
      if (!picked.empty() && fake_all_pso != nullptr) {
        ff7rt::screen::GameState all_gs = gs;
        all_gs.pipeline = fake_all_pso;
        std::vector<ID3D12Resource*> cbs;
        uint64_t box_pixels = 0;
        for (size_t i : picked) {
          cbs.push_back(gpu.Upload(drawn[i].bytes));
          box_pixels += uint64_t(drawn[i].box.right - drawn[i].box.left) * (drawn[i].box.bottom - drawn[i].box.top);
        }
        const double t2_picked = measure_ms([&](ID3D12GraphicsCommandList* list) {
          tin.kind = ff7rt::screen::Kind::kLocalComposite;
          tin.local_clearance = kTier2Clearance;
          for (size_t k = 0; k < picked.size(); ++k) {
            tin.light = cbs[k]->GetGPUVirtualAddress();
            std::string w;
            pass.RecordLocalUnshadowed(list, tin, all_gs, scene_color, drawn[picked[k]].box, draw, &w);
          }
        });
        std::printf("timing: Tier 2 at its %zu picked lamps %.3f ms, every pixel within their reach traced (their "
                    "boxes %.2f screens)\n",
                    picked.size(), t2_picked, double(box_pixels) / (double(width) * height));
        for (ID3D12Resource* cb : cbs) cb->Release();
      }

      for (size_t i = 1; i < lights.size(); ++i) lights[i].cb->Release();
      att_tex->Release();
      qrb->Release();
      qh->Release();
    }

    fit_bad->Release();
    fit_ok->Release();
    readback->Release();
    fake_pso->Release();
    if (fake_all_pso != nullptr) fake_all_pso->Release();
    fake_root->Release();
    rtv_heap->Release();
    scene_color->Release();
    pass.Shutdown();
  }

  return finish();
}
