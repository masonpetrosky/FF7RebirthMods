// SPDX-License-Identifier: MIT

#include "probes.hpp"

#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>

#include "compute.hpp"
#include "kBounceBegin.h"
#include "kBounceClear.h"
#include "kBounceList.h"
#include "kBounceUpdate.h"
#include "kBounceEmissive.h"
#include "kProbeBlend.h"
#include "kProbeSample.h"
#include "kProbeSampleAccumulate.h"
#include "kProbePixel.h"
#include "kProbePixel1.h"
#include "kProbePixel1Accumulate.h"
#include "kPathIndirectBase.h"
#include "kPathIndirectSpecSatin.h"
#include "kPathIndirectSpecMirror.h"
#include "kPathIndirectChar.h"
#include "kProbePixelAccumulate.h"
#include "kProbePixelBegin.h"
#include "kProbePixelExtra.h"
#include "kProbePixelExtra1.h"
#include "kProbePixelTag.h"
#include "kProbePixelGuided.h"
#include "kProbePixelGuidedAccumulate.h"
#include "kProbeGuideBuild.h"
#include "kProbeFloorUpdate.h"
#include "kProbeRestirInitial.h"
#include "kProbeRestirInitial1.h"
#include "kProbeRestirRemember.h"
#include "kProbeRestirShade.h"
#include "kProbeRestirShadeAccumulate.h"
#include "kProbeTrace.h"

namespace ff7rt::probes {
namespace {

// probes.hlsl's ProbeConstants (a root CBV, b2), its cascades first.
struct CascadeConstants {
  int32_t origin[3];
  float spacing;
  uint32_t first_probe, update_first, update_count, period, phase;
  int32_t z_shift;  // probes build 9: kZShift's
  uint32_t padding[2];
};
static_assert(sizeof(CascadeConstants) == 48, "probes.hlsl's Cascade");
struct ProbeConstants {
  CascadeConstants cascades[kCascades];
  float rotation[3][4];
  float hysteresis;
  uint32_t rays, updated, probe_flags;
  float max_distance;
  float centre[3];  // world, cm: the camera the cascades are placed round
  float normal_lift, view_lift;
  uint32_t lamp_count;  // lamps.hlsli's: the lamps at kLamps
  uint32_t responsive;  // probes build 7: the light given changed lately (every texel at the base hysteresis)
  float too_near, behind_margin;  // probes build 8: Settings's (cm; spacings)
  uint32_t bounce_flags;          // bounce_cache.hlsli's kBounceOn
};
static_assert(sizeof(ProbeConstants) == 252, "probes.hlsl's ProbeConstants (a 256-byte slot)");
static_assert(offsetof(ProbeConstants, bounce_flags) == 248, "probes_common.hlsli's bounce_flags");
constexpr uint32_t kOneBounce = 1, kAllProbes = 2, kShowBehind = 4, kShowOff = 8,
                   kAdaptive = 16;  // probes.hlsl's probe_flags
constexpr uint32_t kConstantSlots = 256;  // a ring of 256-byte slots, mapped for good (frames in flight use a few)

// The root signature's parameters (probes.hlsl's registers).
enum Param : UINT {
  kDepth = 0, kGBufferA, kGBufferB, kB, kTlas, kRecords, kUvSoup, kMasks, kAlbedoRecords, kAlbedoTiles,
  kSectionAlbedo, kSoup, kSkyLevel, kView, kConstants, kOut, kRays, kIrradiance, kDistance, kState, kProbeConstants,
  kFit, kLamps, kScreen, kVelocity,
};

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_trace = nullptr;
ID3D12PipelineState* g_blend = nullptr;
ID3D12PipelineState* g_sample = nullptr;
ID3D12PipelineState* g_bounce_clear = nullptr;   // the bounce cache's passes (probes.hlsl)
ID3D12PipelineState* g_bounce_begin = nullptr;
ID3D12PipelineState* g_bounce_list = nullptr;
ID3D12PipelineState* g_bounce_update = nullptr;
ID3D12PipelineState* g_bounce_emissive = nullptr;
uint32_t g_bounce_flags = 0;   // the next RecordTrace's bounce_flags
bool g_bounce_cleared = false;  // the cache's slots cleared since Initialize
ID3D12PipelineState* g_pixel = nullptr;             // the RR form's PixelLight, into B (two traced hits)
ID3D12PipelineState* g_pixel_accumulate = nullptr;  // ... into Out (the tests')
ID3D12PipelineState* g_pixel1 = nullptr;            // ... one traced hit
ID3D12PipelineState* g_pixel1_accumulate = nullptr;
ID3D12PipelineState* g_pixel_begin = nullptr;       // zeroes the compacted character/detail list count
ID3D12PipelineState* g_pixel_extra = nullptr;       // pass 2 on compacted character/detail pixels (two hits)
ID3D12PipelineState* g_pixel_extra1 = nullptr;
ID3D12PipelineState* g_path_base = nullptr;         // Software-SER pass 1: warp-packed checkerboard SHaRC diffuse + compact
ID3D12PipelineState* g_path_spec_satin = nullptr;   // Software-SER pass 2a: compacted satin/glossy specular (r >= 0.12)
ID3D12PipelineState* g_path_spec_mirror = nullptr;  // Software-SER pass 2b: compacted sharp mirror specular (r < 0.12)
ID3D12PipelineState* g_path_char = nullptr;         // Software-SER pass 2c: compacted characters (2 diff + 1-2 spec)
ID3D12PipelineState* g_pixel_tag = nullptr;  // tests only (RecordPixelTag)
// The RR form's guided rays (probes.hlsl, GuideBuild and PixelLight with PIXEL_GUIDED; pixel_guide.hlsli) and their
// buffer (made for the view rect asked; another rect: a new one, the guides fresh).
ID3D12PipelineState* g_guide_build = nullptr;
// The bake's floor (the RR form's PixelLight fits it, probes.hlsl FloorUpdate keeps it; floor.hlsli) and its buffer:
// 16 bytes, a cell 48 bytes and 64 bytes of sums (floor.hlsli's), kFloorCells of them, followed by the compacted list.
ID3D12PipelineState* g_floor_update = nullptr;
ID3D12Resource* g_floor = nullptr;
std::vector<ID3D12Resource*> g_floor_old;
uint64_t g_floor_pixels = 0;
bool g_floor_fresh = false;  // made and not yet zeroed by an update
constexpr uint32_t kFloorCells = 64 * 64 * 32;  // floor.hlsli's
constexpr uint64_t kFloorBytes = 16 + uint64_t{kFloorCells} * (48 + 64);
constexpr uint32_t kPixelExtraGroupsWide = 1024;
ID3D12PipelineState* g_pixel_guided = nullptr;
ID3D12PipelineState* g_pixel_guided_accumulate = nullptr;
ID3D12Resource* g_guide = nullptr;
std::vector<ID3D12Resource*> g_guide_old;  // kept until Shutdown (a list in flight may use it)
uint64_t g_guide_bytes = 0;
uint32_t g_guide_width = 0, g_guide_height = 0;
// ReSTIR GI (probes.hlsl, RestirInitial, RestirShade, RestirRemember) and its buffer (made for the largest view rect
// asked: kRestirHeader bytes, then two arrays of 32-byte reservoirs a pixel).
ID3D12PipelineState* g_restir_initial[2] = {};  // one traced hit, two
ID3D12PipelineState* g_restir_shade = nullptr;
ID3D12PipelineState* g_restir_shade_accumulate = nullptr;
ID3D12PipelineState* g_restir_remember = nullptr;
ID3D12Resource* g_restir = nullptr;
std::vector<ID3D12Resource*> g_restir_old;  // made for a smaller view rect: kept until Shutdown (a list in flight may use it)
uint64_t g_restir_pixels = 0;
constexpr uint64_t kRestirHeader = 144;
ID3D12PipelineState* g_sample_accumulate = nullptr;
ID3D12Resource* g_rays = nullptr;
ID3D12Resource* g_irradiance = nullptr;
ID3D12Resource* g_distance = nullptr;
ID3D12Resource* g_state = nullptr;
ID3D12Resource* g_constants = nullptr;
uint8_t* g_constants_mapped = nullptr;
// The lamps' upload ring: kLampSlots slots, each lamps::kMaxGiven lamps and their grid (lamps::BuildGrid) after them;
// in video memory where the device has a GPU upload heap (build 46), else in system memory, with (build 65) a ring of
// the same slots in video memory that RecordTrace copies a slot into (CopiedLamps).
ID3D12Resource* g_lamps = nullptr;
LampsMemory g_lamps_where = LampsMemory::kSystem;
LampsMemory g_lamps_asked = LampsMemory::kAuto;  // SetLampsMemory
uint8_t* g_lamps_mapped = nullptr;
uint32_t g_lamps_next = 0;
constexpr uint32_t kLampSlots = 128;
constexpr uint64_t kLampSlotBytes = uint64_t{lamps::kMaxGiven} * sizeof(lamps::Lamp) + lamps::kGridMaxBytes;
ID3D12Resource* g_lamps_video = nullptr;  // the copies (a default heap; COMMON between blocks)
uint64_t g_lamps_pending[kLampSlots] = {};  // the bytes UploadLamps wrote into a slot since its copy (0: none)
std::vector<uint8_t> g_grid;  // UploadLamps's grid, built here first
uint32_t g_constants_next = 0;
D3D12_GPU_VIRTUAL_ADDRESS g_constants_last = 0;  // the last update's constants (the blend's and the sampling's)
D3D12_GPU_VIRTUAL_ADDRESS g_lamps_last = 0;      // ... and its lamps (lamps::Upload's; 0: none)
uint32_t g_lamps_count_last = 0;
uint32_t g_updated_last = 0, g_rays_last = 0;    // the last update's probes and rays a probe (the blend's)
uint32_t g_max_updated = 0, g_max_rays = 0;
// Probes build 7: the sun as last given, and the frames left during which every texel takes the base hysteresis after
// a change of the light given (its colour by more than 2%, its direction by more than half a degree, or LightChanged).
// The first frame after Initialize only notes the sun (fresh probes learn at the running mean's pace anyway).
constexpr uint32_t kResponsiveFrames = 640;  // about build 6's time to 90% of a change for the 4 and 16 m probes
bool g_sun_noted = false;
float g_sun_color[3] = {}, g_to_sun[3] = {};
uint32_t g_responsive_left = 0;

constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

uint32_t Hash(uint32_t x) {  // lowbias32, as surface_rays.hlsli's
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// A uniformly random rotation for `frame` (Shoemake's quaternion), as rows.
void Rotation(uint32_t frame, float rows[3][4]) {
  const auto unit = [&](uint32_t salt) { return static_cast<float>(Hash(frame * 3 + salt) >> 8) / 16777216.0f; };
  const float u1 = unit(0x9E3779B9u), u2 = unit(0x7F4A7C15u), u3 = unit(0x94D049BBu);
  const float a = std::sqrt(1 - u1), b = std::sqrt(u1), tau = 6.28318531f;
  const float x = a * std::sin(tau * u2), y = a * std::cos(tau * u2), z = b * std::sin(tau * u3),
              w = b * std::cos(tau * u3);
  const float m[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
                         {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
                         {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) rows[r][c] = m[r][c];
    rows[r][3] = 0;
  }
}

void Bind(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, D3D12_GPU_VIRTUAL_ADDRESS constants,
          D3D12_GPU_VIRTUAL_ADDRESS out, D3D12_GPU_VIRTUAL_ADDRESS screen = 0) {
  list->SetComputeRootSignature(g_root);
  if (in.depth.ptr != 0) list->SetComputeRootDescriptorTable(kDepth, in.depth);
  if (in.gbuffer_a.ptr != 0) list->SetComputeRootDescriptorTable(kGBufferA, in.gbuffer_a);
  if (in.gbuffer_b.ptr != 0) list->SetComputeRootDescriptorTable(kGBufferB, in.gbuffer_b);
  if (in.b.ptr != 0) list->SetComputeRootDescriptorTable(kB, in.b);
  if (in.velocity.ptr != 0)
    list->SetComputeRootDescriptorTable(kVelocity, in.velocity);
  else if (in.gbuffer_a.ptr != 0)
    list->SetComputeRootDescriptorTable(kVelocity, in.gbuffer_a);
  const D3D12_GPU_VIRTUAL_ADDRESS views[9] = {in.tlas,         in.records,        in.uv_soup, in.masks, in.albedo_records,
                                              in.albedo_tiles, in.section_albedo, in.soup,    in.sky_level};
  for (UINT i = 0; i < 9; ++i) list->SetComputeRootShaderResourceView(kTlas + i, views[i]);
  list->SetComputeRootConstantBufferView(kView, in.view);
  uint32_t light[gi::kLightConstants];
  gi::PackLightConstants(in, light);
  list->SetComputeRoot32BitConstants(kConstants, gi::kLightConstants, light, 0);
  if (out != 0) list->SetComputeRootUnorderedAccessView(kOut, out);
  list->SetComputeRootUnorderedAccessView(kRays, g_rays->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(kIrradiance, g_irradiance->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(kDistance, g_distance->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(kState, g_state->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(kProbeConstants, constants);
  list->SetComputeRootUnorderedAccessView(kFit, in.fit);
  // The lamps (only Trace reads them, lamp_count of them): a valid view even with none.
  const D3D12_GPU_VIRTUAL_ADDRESS lamps = g_lamps_last != 0 ? g_lamps_last : g_irradiance->GetGPUVirtualAddress();
  list->SetComputeRootShaderResourceView(kLamps, lamps);
  // The screen probes' buffer (only their passes read it): a valid view without them.
  list->SetComputeRootUnorderedAccessView(kScreen, screen != 0 ? screen : g_irradiance->GetGPUVirtualAddress());
}

}  // namespace

bool Initialize(ID3D12Device* device, uint32_t max_updated, uint32_t max_rays, std::string* error) {
  Shutdown();
  // A frame's probes are one dispatch's groups (Trace: a row of groups a probe; Blend: a group a probe), so at most
  // 65535 of them (probes build 9: deeper cascades, every probe updated a frame as the tests converge them, left every
  // probe off without a word).
  if (max_updated > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) {
    *error = "the probes updated a frame (" + std::to_string(max_updated) + ") are more than a dispatch's " +
             std::to_string(D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) + " groups";
    return false;
  }
  static const D3D12_DESCRIPTOR_RANGE1 ranges[4] = {
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, kVolatile, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, kVolatile, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, kVolatile, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kVolatile, 0},
  };
  // The game's motion vectors (t13: stage 6's reflections at the composite), after every other parameter: the root
  // signature's 64th word.
  static const D3D12_DESCRIPTOR_RANGE1 velocity_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 13, 0, kVolatile, 0};
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (const D3D12_DESCRIPTOR_RANGE1& r : ranges) params.push_back(compute::RootTable(&r));
  for (UINT t = 3; t <= 11; ++t) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(0, 99, gi::kLightConstants));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1));
  for (UINT u = 4; u <= 7; ++u) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, u));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 8));  // the scene's fit (scene_fit.hpp)
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 12));  // the lamps (lamps.hlsli)
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 9));   // the screen probes' (screen_probes.hpp)
  params.push_back(compute::RootTable(&velocity_range));
  g_root = compute::MakeRootSignature(device, params, "the probes'", error);
  if (g_root == nullptr) return false;
  g_trace = compute::MakePipeline(device, g_root, kProbeTrace, sizeof(kProbeTrace), "the probes' rays", error);
  if (g_trace == nullptr) return false;
  g_blend = compute::MakePipeline(device, g_root, kProbeBlend, sizeof(kProbeBlend), "the probes' blend", error);
  if (g_blend == nullptr) return false;
  g_sample = compute::MakePipeline(device, g_root, kProbeSample, sizeof(kProbeSample), "the probes' light", error);
  if (g_sample == nullptr) return false;
  g_pixel = compute::MakePipeline(device, g_root, kProbePixel, sizeof(kProbePixel), "each pixel's own light", error);
  g_pixel_accumulate = compute::MakePipeline(device, g_root, kProbePixelAccumulate, sizeof(kProbePixelAccumulate),
                                             "each pixel's own light (tests' form)", error);
  g_pixel1 = compute::MakePipeline(device, g_root, kProbePixel1, sizeof(kProbePixel1), "each pixel's own light, one hit",
                                  error);
  g_pixel1_accumulate = compute::MakePipeline(device, g_root, kProbePixel1Accumulate, sizeof(kProbePixel1Accumulate),
                                              "each pixel's own light, one hit (tests' form)", error);
  g_pixel_begin = compute::MakePipeline(device, g_root, kProbePixelBegin, sizeof(kProbePixelBegin),
                                        "each pixel's own light's list start", error);
  g_pixel_extra = compute::MakePipeline(device, g_root, kProbePixelExtra, sizeof(kProbePixelExtra),
                                        "each pixel's own light, compacted extras", error);
  g_pixel_extra1 = compute::MakePipeline(device, g_root, kProbePixelExtra1, sizeof(kProbePixelExtra1),
                                         "each pixel's own light, compacted extras one hit", error);
  if (g_pixel == nullptr || g_pixel_accumulate == nullptr || g_pixel1 == nullptr || g_pixel1_accumulate == nullptr ||
      g_pixel_begin == nullptr || g_pixel_extra == nullptr || g_pixel_extra1 == nullptr)
    return false;
  g_guide_build = compute::MakePipeline(device, g_root, kProbeGuideBuild, sizeof(kProbeGuideBuild),
                                        "the guided rays' guides", error);
  g_pixel_guided = compute::MakePipeline(device, g_root, kProbePixelGuided, sizeof(kProbePixelGuided),
                                         "each pixel's own light, guided", error);
  g_pixel_guided_accumulate = compute::MakePipeline(device, g_root, kProbePixelGuidedAccumulate,
                                                    sizeof(kProbePixelGuidedAccumulate),
                                                    "each pixel's own light, guided (tests' form)", error);
  if (g_guide_build == nullptr || g_pixel_guided == nullptr || g_pixel_guided_accumulate == nullptr) return false;
  g_floor_update = compute::MakePipeline(device, g_root, kProbeFloorUpdate, sizeof(kProbeFloorUpdate),
                                         "the bake's floor's cells", error);
  if (g_floor_update == nullptr) return false;
  g_restir_initial[0] = compute::MakePipeline(device, g_root, kProbeRestirInitial1, sizeof(kProbeRestirInitial1),
                                              "ReSTIR GI's samples, one hit", error);
  g_restir_initial[1] = compute::MakePipeline(device, g_root, kProbeRestirInitial, sizeof(kProbeRestirInitial),
                                              "ReSTIR GI's samples", error);
  g_restir_shade = compute::MakePipeline(device, g_root, kProbeRestirShade, sizeof(kProbeRestirShade),
                                         "ReSTIR GI's shading", error);
  g_restir_shade_accumulate = compute::MakePipeline(device, g_root, kProbeRestirShadeAccumulate,
                                                    sizeof(kProbeRestirShadeAccumulate),
                                                    "ReSTIR GI's shading (tests' form)", error);
  g_restir_remember = compute::MakePipeline(device, g_root, kProbeRestirRemember, sizeof(kProbeRestirRemember),
                                            "ReSTIR GI's view kept", error);
  if (g_restir_initial[0] == nullptr || g_restir_initial[1] == nullptr || g_restir_shade == nullptr ||
      g_restir_shade_accumulate == nullptr || g_restir_remember == nullptr)
    return false;
  g_sample_accumulate = compute::MakePipeline(device, g_root, kProbeSampleAccumulate, sizeof(kProbeSampleAccumulate),
                                              "the probes' light (tests' form)", error);
  if (g_sample_accumulate == nullptr) return false;
  g_bounce_clear = compute::MakePipeline(device, g_root, kBounceClear, sizeof(kBounceClear), "the bounce cache's clear",
                                         error);
  g_bounce_begin = compute::MakePipeline(device, g_root, kBounceBegin, sizeof(kBounceBegin), "the bounce cache's start",
                                         error);
  g_bounce_list = compute::MakePipeline(device, g_root, kBounceList, sizeof(kBounceList), "the bounce cache's list",
                                        error);
  g_bounce_update = compute::MakePipeline(device, g_root, kBounceUpdate, sizeof(kBounceUpdate),
                                          "the bounce cache's rays", error);
  g_bounce_emissive = compute::MakePipeline(device, g_root, kBounceEmissive, sizeof(kBounceEmissive),
                                            "the bounce cache's emissive injection", error);
  if (g_bounce_clear == nullptr || g_bounce_begin == nullptr || g_bounce_list == nullptr ||
      g_bounce_update == nullptr || g_bounce_emissive == nullptr)
    return false;
  g_path_base = compute::MakePipeline(device, g_root, kPathIndirectBase, sizeof(kPathIndirectBase),
                                      "path-traced indirect base (checkerboard SHaRC + SER compact)", error);
  g_path_spec_satin = compute::MakePipeline(device, g_root, kPathIndirectSpecSatin, sizeof(kPathIndirectSpecSatin),
                                            "path-traced indirect satin specular", error);
  g_path_spec_mirror = compute::MakePipeline(device, g_root, kPathIndirectSpecMirror, sizeof(kPathIndirectSpecMirror),
                                             "path-traced indirect mirror specular", error);
  g_path_char = compute::MakePipeline(device, g_root, kPathIndirectChar, sizeof(kPathIndirectChar),
                                      "path-traced indirect characters", error);
  if (g_path_base == nullptr || g_path_spec_satin == nullptr || g_path_spec_mirror == nullptr || g_path_char == nullptr)
    return false;
  g_max_updated = max_updated;
  g_max_rays = std::min(max_rays, kMaxRays);
  const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  g_rays = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT,
                               uint64_t{max_updated} * (g_max_rays + kFixedRays) * kRayBytes, uav,
                               D3D12_RESOURCE_STATE_COMMON);
  // The irradiance maps, then each probe's texels' moments (probes.hlsl, kTexelMoments, from the same kDims: probes
  // build 7).
  g_irradiance = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT,
                                     uint64_t{kProbes} * (kIrradianceBytes + kMomentsBytes), uav,
                                     D3D12_RESOURCE_STATE_COMMON);
  g_distance = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kProbes} * kDistanceBytes, uav,
                                   D3D12_RESOURCE_STATE_COMMON);
  // The probes' states, then the bounce cache (bounce_cache.hlsli).
  g_state = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kProbes} * kStateBytes + kBounceBytes, uav,
                                D3D12_RESOURCE_STATE_COMMON);
  g_bounce_cleared = false;
  g_constants = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kConstantSlots} * 256,
                                    D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  // Build 46: the lamps' ring in video memory the CPU writes (a GPU upload heap: Resizable BAR) where the device has
  // one. A ray's hit reads every lamp of its cell, and from system memory each read crossed PCIe (session 80: 9367's
  // pixel pass with 520 lamps given 6.94 ms, 3.89 from video memory, the light the same; 130 alone 3.10 either way).
  // Build 65: where it has none, an upload heap the copies into video memory are made from.
  D3D12_FEATURE_DATA_D3D12_OPTIONS16 options16 = {};
  if (g_lamps_asked == LampsMemory::kAuto &&
      SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &options16, sizeof(options16))) &&
      options16.GPUUploadHeapSupported)
    g_lamps = compute::MakeBuffer(device, D3D12_HEAP_TYPE_GPU_UPLOAD, kLampSlots * kLampSlotBytes,
                                  D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  g_lamps_where = LampsMemory::kGpuUploadHeap;
  if (g_lamps == nullptr) {
    g_lamps = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, kLampSlots * kLampSlotBytes,
                                  D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    g_lamps_where = LampsMemory::kSystem;
    if (g_lamps_asked != LampsMemory::kSystem) {
      g_lamps_video = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kLampSlots * kLampSlotBytes,
                                          D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
      if (g_lamps_video != nullptr) {
        g_lamps_where = LampsMemory::kCopied;
        g_lamps_video->SetName(L"FF7RT lamps (copies)");
      }
    }
  }
  for (uint64_t& bytes : g_lamps_pending) bytes = 0;
  void* mapped = nullptr;
  void* lamps_mapped = nullptr;
  if (g_rays == nullptr || g_irradiance == nullptr || g_distance == nullptr || g_state == nullptr ||
      g_constants == nullptr || g_lamps == nullptr || FAILED(g_constants->Map(0, nullptr, &mapped)) ||
      mapped == nullptr || FAILED(g_lamps->Map(0, nullptr, &lamps_mapped)) || lamps_mapped == nullptr) {
    *error = "the probes' buffers were not made";
    return false;
  }
  g_constants_mapped = static_cast<uint8_t*>(mapped);
  g_lamps_mapped = static_cast<uint8_t*>(lamps_mapped);
  g_lamps_next = 0;
  g_constants_next = 0;
  g_constants_last = 0;
  g_lamps_last = 0;
  g_lamps_count_last = 0;
  g_updated_last = g_rays_last = 0;
  g_sun_noted = false;
  g_responsive_left = 0;
  g_rays->SetName(L"FF7RT probe rays");
  g_irradiance->SetName(L"FF7RT probe irradiance");
  g_distance->SetName(L"FF7RT probe distance");
  g_state->SetName(L"FF7RT probe state");
  g_constants->SetName(L"FF7RT probe constants");
  g_lamps->SetName(L"FF7RT lamps");
  return true;
}

void Shutdown() {
  if (g_constants != nullptr && g_constants_mapped != nullptr) g_constants->Unmap(0, nullptr);
  g_constants_mapped = nullptr;
  if (g_lamps != nullptr && g_lamps_mapped != nullptr) g_lamps->Unmap(0, nullptr);
  g_lamps_mapped = nullptr;
  for (IUnknown* p : {static_cast<IUnknown*>(g_trace), static_cast<IUnknown*>(g_blend),
                      static_cast<IUnknown*>(g_sample), static_cast<IUnknown*>(g_sample_accumulate),
                      static_cast<IUnknown*>(g_pixel), static_cast<IUnknown*>(g_pixel_accumulate),
                      static_cast<IUnknown*>(g_pixel1), static_cast<IUnknown*>(g_pixel1_accumulate),
                      static_cast<IUnknown*>(g_pixel_begin), static_cast<IUnknown*>(g_pixel_extra),
                      static_cast<IUnknown*>(g_pixel_extra1), static_cast<IUnknown*>(g_path_base),
                      static_cast<IUnknown*>(g_path_spec_satin), static_cast<IUnknown*>(g_path_spec_mirror),
                      static_cast<IUnknown*>(g_path_char),
                      static_cast<IUnknown*>(g_restir_initial[0]), static_cast<IUnknown*>(g_restir_initial[1]),
                      static_cast<IUnknown*>(g_restir_shade), static_cast<IUnknown*>(g_restir_shade_accumulate),
                      static_cast<IUnknown*>(g_restir_remember), static_cast<IUnknown*>(g_restir),
                      static_cast<IUnknown*>(g_root),
                      static_cast<IUnknown*>(g_rays), static_cast<IUnknown*>(g_irradiance),
                      static_cast<IUnknown*>(g_distance), static_cast<IUnknown*>(g_state),
                      static_cast<IUnknown*>(g_constants), static_cast<IUnknown*>(g_lamps),
                      static_cast<IUnknown*>(g_lamps_video)})
    compute::Release(p);
  g_trace = g_blend = g_sample = g_sample_accumulate = g_pixel = g_pixel_accumulate = g_pixel1 = g_pixel1_accumulate =
      g_pixel_begin = g_pixel_extra = g_pixel_extra1 = g_path_base = g_path_spec_satin = g_path_spec_mirror =
          g_path_char = nullptr;
  g_restir_initial[0] = g_restir_initial[1] = g_restir_shade = g_restir_shade_accumulate = g_restir_remember = nullptr;
  g_restir = nullptr;
  compute::Release(g_pixel_tag);
  g_pixel_tag = nullptr;
  for (IUnknown* p : {static_cast<IUnknown*>(g_guide_build), static_cast<IUnknown*>(g_pixel_guided),
                      static_cast<IUnknown*>(g_pixel_guided_accumulate), static_cast<IUnknown*>(g_guide)})
    compute::Release(p);
  g_guide_build = g_pixel_guided = g_pixel_guided_accumulate = nullptr;
  for (IUnknown* p : {static_cast<IUnknown*>(g_floor_update), static_cast<IUnknown*>(g_floor)}) compute::Release(p);
  for (IUnknown* p : {static_cast<IUnknown*>(g_bounce_clear), static_cast<IUnknown*>(g_bounce_begin),
                      static_cast<IUnknown*>(g_bounce_list), static_cast<IUnknown*>(g_bounce_update),
                      static_cast<IUnknown*>(g_bounce_emissive)})
    compute::Release(p);
  g_bounce_clear = g_bounce_begin = g_bounce_list = g_bounce_update = g_bounce_emissive = nullptr;
  g_bounce_cleared = false;
  g_floor_update = nullptr;
  g_floor = nullptr;
  for (ID3D12Resource* r : g_floor_old) compute::Release(r);
  g_floor_old.clear();
  g_floor_pixels = 0;
  g_guide = nullptr;
  for (ID3D12Resource* r : g_guide_old) compute::Release(r);
  g_guide_old.clear();
  g_guide_bytes = 0;
  g_guide_width = g_guide_height = 0;
  for (ID3D12Resource* r : g_restir_old) compute::Release(r);
  g_restir_old.clear();
  g_restir_pixels = 0;
  g_root = nullptr;
  g_rays = g_irradiance = g_distance = g_state = g_constants = g_lamps = g_lamps_video = nullptr;
  g_constants_last = 0;
}

bool ready() { return g_trace != nullptr && g_blend != nullptr && g_sample != nullptr && g_constants_mapped != nullptr; }

void LightChanged() { g_responsive_left = kResponsiveFrames; }

D3D12_GPU_VIRTUAL_ADDRESS UploadLamps(const lamps::Lamp* lamps, uint32_t count, bool grid, lamps::GridStats* stats) {
  if (g_lamps_mapped == nullptr || lamps == nullptr || count == 0) return 0;
  const uint32_t slot = g_lamps_next;
  g_lamps_next = (g_lamps_next + 1) % kLampSlots;
  count = std::min(count, lamps::kMaxGiven);
  memcpy(g_lamps_mapped + slot * kLampSlotBytes, lamps, count * sizeof(lamps::Lamp));
  g_grid.clear();
  if (grid) {
    lamps::BuildGrid(lamps, count, &g_grid, stats);
  } else {
    g_grid.resize(lamps::kGridHeaderBytes, 0);  // no cells: every lamp tested
    if (stats != nullptr) *stats = lamps::GridStats{};
  }
  memcpy(g_lamps_mapped + slot * kLampSlotBytes + count * sizeof(lamps::Lamp), g_grid.data(), g_grid.size());
  if (g_lamps_video != nullptr) g_lamps_pending[slot] = count * sizeof(lamps::Lamp) + g_grid.size();
  return g_lamps->GetGPUVirtualAddress() + slot * kLampSlotBytes;
}

void SetLampsMemory(LampsMemory asked) { g_lamps_asked = asked; }
LampsMemory LampsWhere() { return g_lamps_where; }

ID3D12Resource* IrradianceBuffer() { return g_irradiance; }
ID3D12Resource* StateBuffer() { return g_state; }
ID3D12Resource* RaysBuffer() { return g_rays; }
ID3D12Resource* DistanceBuffer() { return g_distance; }

uint32_t UpdatedCount(const Settings& settings) {
  uint32_t n = 0;
  for (uint32_t c = 0; c < kCascades; ++c) n += kProbesPerCascade / std::max(settings.periods[c], 1u);
  return n;
}

void Place(const float camera[3], int origins[kCascades][3]) {
  for (uint32_t c = 0; c < kCascades; ++c)
    for (int a = 0; a < 3; ++a)
      origins[c][a] = static_cast<int>(std::floor(camera[a] / kSpacing[c])) - kDims[a] / 2 + (a == 2 ? kZShift[c] : 0);
}

void RecordBegin(ID3D12GraphicsCommandList* list) {
  for (ID3D12Resource* r : {g_rays, g_irradiance, g_distance, g_state})
    compute::Transition(list, r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (g_lamps_video != nullptr)
    compute::Transition(list, g_lamps_video, D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void RecordEnd(ID3D12GraphicsCommandList* list) {
  for (ID3D12Resource* r : {g_rays, g_irradiance, g_distance, g_state})
    compute::Transition(list, r, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (g_lamps_video != nullptr)
    compute::Transition(list, g_lamps_video, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_COMMON);
}

namespace {

// Build 65: the copy in video memory of the upload ring's slot at `address`, made in `list` (in a probes block) if
// UploadLamps wrote the slot since its last copy; an address outside the ring as it is. The copy holds until the
// slot is written again, so the passes after the trace (the pixel light, the screen probes, the reflections) and
// later frames given the same slot (the tests) read it.
D3D12_GPU_VIRTUAL_ADDRESS CopiedLamps(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS address) {
  const D3D12_GPU_VIRTUAL_ADDRESS base = g_lamps->GetGPUVirtualAddress();
  if (g_lamps_video == nullptr || address < base || address >= base + kLampSlots * kLampSlotBytes) return address;
  const uint64_t offset = address - base;
  const uint64_t slot_at = offset / kLampSlotBytes * kLampSlotBytes;
  uint64_t& pending = g_lamps_pending[offset / kLampSlotBytes];
  if (pending != 0) {
    compute::Transition(list, g_lamps_video, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(g_lamps_video, slot_at, g_lamps, slot_at, pending);
    compute::Transition(list, g_lamps_video, D3D12_RESOURCE_STATE_COPY_DEST,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    pending = 0;
  }
  return g_lamps_video->GetGPUVirtualAddress() + offset;
}

}  // namespace

void RecordTrace(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3], uint32_t frame,
                 const Settings& settings, D3D12_GPU_VIRTUAL_ADDRESS lamps, uint32_t lamp_count) {
  if (!ready() || in.fit == 0) return;
  ProbeConstants k = {};
  int origins[kCascades][3];
  Place(camera, origins);
  uint32_t first = 0;
  for (uint32_t c = 0; c < kCascades; ++c) {
    const uint32_t period = std::max(settings.periods[c], 1u);
    CascadeConstants& cc = k.cascades[c];
    memcpy(cc.origin, origins[c], sizeof(cc.origin));
    cc.z_shift = kZShift[c];
    cc.spacing = kSpacing[c];
    cc.first_probe = c * kProbesPerCascade;
    cc.update_first = first;
    cc.update_count = kProbesPerCascade / period;
    cc.period = period;
    cc.phase = frame % period;
    first += cc.update_count;
  }
  Rotation(frame, k.rotation);
  k.hysteresis = settings.hysteresis;
  k.rays = std::min(settings.rays, g_max_rays);
  k.updated = std::min(first, g_max_updated);
  k.probe_flags = (settings.one_bounce ? kOneBounce : 0) | (settings.sample_mode == 1 ? kAllProbes : 0) |
                  (settings.sample_mode == 2 ? kShowBehind : 0) | (settings.sample_mode == 3 ? kShowOff : 0) |
                  (settings.adaptive_hysteresis ? kAdaptive : 0);
  k.max_distance = settings.max_distance;
  memcpy(k.centre, camera, sizeof(k.centre));
  k.normal_lift = settings.normal_lift;
  k.view_lift = settings.view_lift;
  k.lamp_count = lamps != 0 ? std::min(lamp_count, lamps::kMaxGiven) : 0;
  k.too_near = settings.too_near;
  k.behind_margin = settings.behind_margin;
  k.bounce_flags = g_bounce_flags;
  {
    const auto luminance = [](const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
    if (g_sun_noted) {
      const float before = luminance(g_sun_color), now = luminance(in.sun_color);
      float color_change = 0;
      for (int i = 0; i < 3; ++i)
        color_change = std::max(color_change, std::fabs(in.sun_color[i] - g_sun_color[i]) / std::max(before, 1e-3f));
      const float facing = in.to_sun[0] * g_to_sun[0] + in.to_sun[1] * g_to_sun[1] + in.to_sun[2] * g_to_sun[2];
      if (color_change > 0.02f || std::fabs(now - before) > 0.02f * std::max(before, 1e-3f) || facing < 0.99996f)
        g_responsive_left = kResponsiveFrames;
    }
    if (!g_sun_noted || g_responsive_left == kResponsiveFrames) {
      memcpy(g_sun_color, in.sun_color, sizeof(g_sun_color));
      memcpy(g_to_sun, in.to_sun, sizeof(g_to_sun));
      g_sun_noted = true;
    }
    k.responsive = g_responsive_left > 0 ? 1 : 0;
    if (g_responsive_left > 0) --g_responsive_left;
  }
  g_lamps_last = lamps != 0 ? CopiedLamps(list, lamps) : 0;  // build 65: its copy, where the lamps are copied
  g_lamps_count_last = k.lamp_count;
  const uint32_t slot = g_constants_next;
  g_constants_next = (g_constants_next + 1) % kConstantSlots;
  memcpy(g_constants_mapped + uint64_t{slot} * 256, &k, sizeof(k));
  g_constants_last = g_constants->GetGPUVirtualAddress() + uint64_t{slot} * 256;
  g_updated_last = k.updated;
  g_rays_last = k.rays;
  if (k.updated == 0 || k.rays == 0) return;
  Bind(list, in, g_constants_last, 0);
  list->SetPipelineState(g_trace);
  list->Dispatch((k.rays + kFixedRays + 63) / 64, k.updated, 1);  // a row of groups a probe (probes.hlsl, Trace)
  compute::UavBarrier(list);
}

void SetBounceCache(bool on, bool now, bool age_by_frame) {
  g_bounce_flags = on ? (1u | (age_by_frame ? 2u : 0u)) : 0u;
  if (now && g_constants_last != 0 && g_constants_mapped != nullptr) {
    const uint64_t slot = (g_constants_last - g_constants->GetGPUVirtualAddress()) / 256;
    memcpy(g_constants_mapped + slot * 256 + offsetof(ProbeConstants, bounce_flags), &g_bounce_flags, 4);
  }
}

bool BounceCacheOn() { return (g_bounce_flags & 1u) != 0; }

// bounce_cache.hlsli's kBounceCountAt: after the probes' states, the slots' keys, frames, points, lights, next lights
// and list (44 B per slot; kBounceEmissiveAt sits after the 16 B count/clock header).
uint64_t BounceCountOffset() { return uint64_t{kProbes} * kStateBytes + uint64_t{kBounceSlots} * 44; }

void RecordBounceEmissive(ID3D12GraphicsCommandList* list, const gi::LightInputs& in) {
  if (!ready() || g_bounce_emissive == nullptr || in.fit == 0 || g_constants_last == 0 || g_bounce_flags == 0 ||
      !g_bounce_cleared || in.width == 0 || in.height == 0 || in.b.ptr == 0 || !(in.pre_exposure > 0.0f))
    return;
  gi::LightInputs p = in;
  p.rays = in.velocity.ptr != 0 ? 1u : 0u;
  Bind(list, p, g_constants_last, 0);
  list->SetPipelineState(g_bounce_emissive);
  const uint32_t qw = (in.width + 3u) / 4u;
  const uint32_t qh = (in.height + 3u) / 4u;
  list->Dispatch((qw + 7u) / 8u, (qh + 7u) / 8u, 1);
  compute::UavBarrier(list);
}

void RecordBounceCache(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, bool fresh) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || g_bounce_flags == 0) return;
  Bind(list, in, g_constants_last, 0);
  const UINT groups = (kBounceSlots + 63) / 64;
  if (fresh || !g_bounce_cleared) {
    list->SetPipelineState(g_bounce_clear);
    list->Dispatch(groups, 1, 1);
    compute::UavBarrier(list);
    g_bounce_cleared = true;
  }
  list->SetPipelineState(g_bounce_begin);
  list->Dispatch(1, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(g_bounce_list);
  list->Dispatch(groups, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(g_bounce_update);
  list->Dispatch(groups, 1, 1);  // threads past the list's count return at once
  compute::UavBarrier(list);
}

void RecordBlend(ID3D12GraphicsCommandList* list, const gi::LightInputs& in) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || g_updated_last == 0 || g_rays_last == 0) return;
  Bind(list, in, g_constants_last, 0);
  list->SetPipelineState(g_blend);
  list->Dispatch(g_updated_last, 1, 1);
  compute::UavBarrier(list);
}

void RecordUpdate(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3], uint32_t frame,
                  const Settings& settings, D3D12_GPU_VIRTUAL_ADDRESS lamps, uint32_t lamp_count) {
  RecordTrace(list, in, camera, frame, settings, lamps, lamp_count);
  RecordBlend(list, in);
}

void RecordSample(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, D3D12_GPU_VIRTUAL_ADDRESS out) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0) return;
  Bind(list, in, g_constants_last, out);
  list->SetPipelineState(out != 0 ? g_sample_accumulate : g_sample);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
}

void RecordPixelTag(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, D3D12_GPU_VIRTUAL_ADDRESS out) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0 || out == 0) return;
  if (g_pixel_tag == nullptr) {  // tests only: made on first use, released with the others
    ID3D12Device* device = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
    std::string error;
    g_pixel_tag = compute::MakePipeline(device, g_root, kProbePixelTag, sizeof(kProbePixelTag),
                                        "each pixel's light's tags", &error);
    device->Release();
    if (g_pixel_tag == nullptr) return;
  }
  gi::LightInputs p = in;
  p.rays = 1;
  Bind(list, p, g_constants_last, out);
  list->SetPipelineState(g_pixel_tag);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
}

void MakeFloor(ID3D12GraphicsCommandList* list, uint64_t pixels = 0) {
  const uint64_t want = std::max<uint64_t>(pixels, g_floor_pixels);
  if (g_floor == nullptr || pixels > g_floor_pixels) {
    ID3D12Device* device = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
    const uint64_t bytes = kFloorBytes + 16 + want * 4;
    ID3D12Resource* made = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    device->Release();
    if (made == nullptr) return;
    made->SetName(L"FF7RT the bake's floor");
    if (g_floor != nullptr) g_floor_old.push_back(g_floor);
    g_floor = made;
    g_floor_pixels = want;
    // Zeroed by its first update (keys none: every cell taken afresh, sums cleared) before any read of it.
    g_floor_fresh = true;
  }
}

void RecordFloor(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, bool fresh) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0) return;
  MakeFloor(list, uint64_t{in.width} * in.height);
  if (g_floor == nullptr) return;
  fresh = fresh || g_floor_fresh;
  g_floor_fresh = false;
  gi::LightInputs p = in;
  p.rays = fresh ? 0x8000u : 0u;
  Bind(list, p, g_constants_last, 0, g_floor->GetGPUVirtualAddress());
  list->SetPipelineState(g_floor_update);
  list->Dispatch((kFloorCells + 63) / 64, 1, 1);
  compute::UavBarrier(list);
}

void RecordPixelGuided(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, bool fresh,
                       D3D12_GPU_VIRTUAL_ADDRESS out) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0) return;
  const uint64_t tiles = uint64_t{(in.width + 15) / 16} * ((in.height + 15) / 16);
  const uint64_t bytes = 16 + uint64_t{in.width} * in.height * 8 + tiles * 256 * 4;  // 16 x 16 cells a tile
  if (g_guide == nullptr || g_guide_bytes < bytes) {
    ID3D12Device* device = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
    ID3D12Resource* made = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    device->Release();
    if (made == nullptr) return;
    made->SetName(L"FF7RT guided rays' guides");
    if (g_guide != nullptr) g_guide_old.push_back(g_guide);
    g_guide = made;
    g_guide_bytes = bytes;
    fresh = true;
  }
  if (in.width != g_guide_width || in.height != g_guide_height) fresh = true;  // the layout follows the rect
  g_guide_width = in.width;
  g_guide_height = in.height;
  gi::LightInputs p = in;
  p.rays = 1u | (fresh ? 0x8000u : 0u);
  const D3D12_GPU_VIRTUAL_ADDRESS buffer = g_guide->GetGPUVirtualAddress();
  Bind(list, p, g_constants_last, out, buffer);
  list->SetPipelineState(g_guide_build);
  list->Dispatch((in.width + 15) / 16, (in.height + 15) / 16, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(out != 0 ? g_pixel_guided_accumulate : g_pixel_guided);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  compute::UavBarrier(list);
}

void RecordPixelLight(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, uint32_t rays, uint32_t hits,
                      D3D12_GPU_VIRTUAL_ADDRESS out, uint32_t character_rays, uint32_t character_reach,
                      bool with_floor, uint32_t details, void (*before_extra)(void*), void* context,
                      uint32_t extra_hits, bool characters_only, uint32_t diag_pass) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0) return;
  const bool split = out == 0 && (character_rays > 1 || character_reach > 0) && (details & 2u) == 0;
  const uint64_t pixels = uint64_t{in.width} * in.height;
  if (with_floor || split) MakeFloor(list, split ? pixels : 0);
  gi::LightInputs p = in;
  with_floor = with_floor && g_floor != nullptr;
  const bool do_split = split && g_floor != nullptr;
  p.rays = std::max(1u, std::min(rays, 127u)) | (characters_only ? 0x80u : 0u) |
           (std::min(character_rays, 15u) << 8) | (std::min(character_reach, 7u) << 12) | (with_floor ? 0x8000u : 0u);
  // PixelLight's detail pixels + bits 2-5 detail_rays + bit 6 + bit 7 hair the characters' + bits 16-21 diag + bits 22-25
  // the far field's lookups + bit 26 the environment's first hop meeting the characters and props too, bit 27 the
  // characters' (build 49), bits 28-31 the characters' open directions' tests over 4 (build 49; 0: twice the far
  // field's lookups). The diag bits in one pass alone (diag_pass): the characters' pass gets its own samples_pitch.
  constexpr uint32_t kDiagBits = 0x3Fu << 16;
  p.samples_pitch = diag_pass == 2 ? details & ~kDiagBits : details;
  const uint32_t extra_details = diag_pass == 1 ? details & ~kDiagBits : details;
  Bind(list, p, g_constants_last, out, (with_floor || do_split) ? g_floor->GetGPUVirtualAddress() : 0);
  if (do_split) {
    list->SetPipelineState(g_pixel_begin);
    list->Dispatch(1, 1, 1);
    compute::UavBarrier(list);
  }
  list->SetPipelineState(hits <= 1 ? (out != 0 ? g_pixel1_accumulate : g_pixel1)
                                    : (out != 0 ? g_pixel_accumulate : g_pixel));
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  if (do_split) {
    compute::UavBarrier(list);
    if (before_extra != nullptr) before_extra(context);
    const uint32_t groups = static_cast<uint32_t>((pixels + 63) / 64);
    list->SetPipelineState((extra_hits != 0 ? extra_hits : hits) <= 1 ? g_pixel_extra1 : g_pixel_extra);
    if (extra_details != p.samples_pitch)  // gi::PackLightConstants' word 20
      list->SetComputeRoot32BitConstant(kConstants, extra_details, 20);
    list->Dispatch(std::min(groups, kPixelExtraGroupsWide), (groups + kPixelExtraGroupsWide - 1) / kPixelExtraGroupsWide,
                   1);
    compute::UavBarrier(list);
  }
}

void RecordPathIndirect(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, uint32_t /*hits*/,
                        D3D12_GPU_VIRTUAL_ADDRESS reflect_buffer, bool with_floor, bool contact, bool emissive,
                        uint32_t emissive_k, bool sky_to_composite, uint32_t quality) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0 || reflect_buffer == 0)
    return;
  const uint64_t pixels = uint64_t{in.width} * in.height;
  // Reserve 2 * pixels uints in g_floor's compacted worklist: [0..pixels-1] for satin (front) + mirror (back), and
  // [pixels..2*pixels-1] for characters, so even 100% character close-ups never overflow.
  MakeFloor(list, pixels * 2u);
  if (g_floor == nullptr) return;
  gi::LightInputs p = in;
  const uint32_t ek = emissive_k >= 63u ? 31u : std::min(emissive_k, 30u);
  p.rays = 1u | ((quality & 3u) << 4) | (ek << 8) | (sky_to_composite ? 0x2000u : 0u) | (emissive ? 0x4000u : 0u) |
           (with_floor ? 0x8000u : 0u);
  p.samples_pitch = contact ? 0x4000000u : 0u;
  Bind(list, p, g_constants_last, reflect_buffer, g_floor->GetGPUVirtualAddress());
  list->SetPipelineState(g_pixel_begin);
  list->Dispatch(1, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(g_path_base);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  compute::UavBarrier(list);
  // Satin, Mirror, and Character pixels are 100% mutually exclusive (disjoint Out & EnvironmentIrradianceB indices):
  // dispatch all three back-to-back without inter-pass barriers so the GPU overlaps their tail waves concurrently.
  const uint32_t groups = static_cast<uint32_t>((pixels + 63) / 64);
  const uint32_t gx = std::min(groups, kPixelExtraGroupsWide);
  const uint32_t gy = (groups + kPixelExtraGroupsWide - 1) / kPixelExtraGroupsWide;
  list->SetPipelineState(g_path_spec_satin);
  list->Dispatch(gx, gy, 1);
  list->SetPipelineState(g_path_spec_mirror);
  list->Dispatch(gx, gy, 1);
  list->SetPipelineState(g_path_char);
  list->Dispatch(gx, gy, 1);
  compute::UavBarrier(list);
}

void RecordRestir(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const RestirSettings& settings,
                  D3D12_GPU_VIRTUAL_ADDRESS out) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0) return;
  const uint64_t pixels = uint64_t{in.width} * in.height;
  bool fresh = settings.fresh;
  if (g_restir == nullptr || g_restir_pixels < pixels) {
    ID3D12Device* device = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
    ID3D12Resource* made = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kRestirHeader + pixels * 64,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    device->Release();
    if (made == nullptr) return;
    made->SetName(L"FF7RT ReSTIR GI reservoirs");
    if (g_restir != nullptr) g_restir_old.push_back(g_restir);
    g_restir = made;
    g_restir_pixels = pixels;
    fresh = true;
  }
  gi::LightInputs k = in;
  k.rays = (std::min(settings.spatial, 15u)) | (std::min(settings.m_cap, 63u) << 4) | (fresh ? 0x400u : 0u) |
           (settings.permute ? 0u : 0x800u);
  const D3D12_GPU_VIRTUAL_ADDRESS buffer = g_restir->GetGPUVirtualAddress();
  Bind(list, k, g_constants_last, 0, buffer);
  list->SetPipelineState(g_restir_initial[settings.hits <= 1 ? 0 : 1]);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  compute::UavBarrier(list);
  Bind(list, k, g_constants_last, out, buffer);
  list->SetPipelineState(out != 0 ? g_restir_shade_accumulate : g_restir_shade);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(g_restir_remember);
  list->Dispatch(1, 1, 1);
  compute::UavBarrier(list);
}

ID3D12Resource* RestirBuffer() { return g_restir; }
ID3D12Resource* FloorBuffer() { return g_floor; }

ID3D12RootSignature* RootSignature() { return g_root; }

void RecordWithProbes(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, ID3D12PipelineState* pso,
                      D3D12_GPU_VIRTUAL_ADDRESS out, D3D12_GPU_VIRTUAL_ADDRESS screen, uint32_t groups_x,
                      uint32_t groups_y) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || pso == nullptr || groups_x == 0 || groups_y == 0) return;
  Bind(list, in, g_constants_last, out, screen);
  list->SetPipelineState(pso);
  list->Dispatch(groups_x, groups_y, 1);
}

void RecordGather(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, ID3D12PipelineState* gather,
                  D3D12_GPU_VIRTUAL_ADDRESS out, uint32_t step) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0 || gather == nullptr ||
      out == 0 || step == 0)
    return;
  gi::LightInputs g = in;
  g.samples_pitch = step;  // Gather's step (a light constant Gather has no other use for)
  Bind(list, g, g_constants_last, out);
  list->SetPipelineState(gather);
  const uint32_t w = (in.width + step / 2 - 1) / step, h = (in.height + step / 2 - 1) / step;  // its pixels
  list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
}

D3D12_GPU_VIRTUAL_ADDRESS LastLamps(uint32_t* count) {
  if (count != nullptr) *count = g_lamps_last != 0 ? g_lamps_count_last : 0;
  return g_lamps_last;
}

}  // namespace ff7rt::probes
