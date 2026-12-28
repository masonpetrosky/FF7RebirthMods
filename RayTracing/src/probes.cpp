// SPDX-License-Identifier: MIT

#include "probes.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>

#include "compute.hpp"
#include "kBounceBegin.h"
#include "kBounceClear.h"
#include "kBounceEmissive.h"
#include "kBounceList.h"
#include "kBounceUpdate.h"
#include "kMovingUpdate.h"
#include "kPathGlow.h"
#include "kPathIndirectBase.h"
#include "kPathIndirectChar.h"
#include "kPathIndirectPairs.h"
#include "kPathIndirectSpec.h"
#include "kProbeAsked.h"
#include "kProbeBlend.h"
#include "kProbePixel.h"
#include "kProbePixel1.h"
#include "kProbePixelBegin.h"
#include "kProbePixelCached.h"
#include "kProbePixelExtra.h"
#include "kProbePixelExtra1.h"
#include "kProbeRooms.h"
#include "kProbeSample.h"
#include "kProbeTrace.h"
#ifdef FF7RT_TEST_SHADERS
#include "kProbePixel1Accumulate.h"
#include "kProbePixelAccumulate.h"
#include "kProbePixelTag.h"
#include "kProbeSampleAccumulate.h"
#endif

namespace ff7rt::probes {
namespace {

// probes_shared.h's ProbeConstants (a root CBV, b2), its cascades first.
struct CascadeConstants {
  FF7RT_CASCADE_FIELDS
};
static_assert(sizeof(CascadeConstants) == 48, "probes_shared.h's Cascade");
struct ProbeConstants {
  FF7RT_PROBE_CONSTANTS_FIELDS(CascadeConstants)
};
static_assert(sizeof(ProbeConstants) == 256, "probes_shared.h's ProbeConstants (a 256-byte slot)");
static_assert(offsetof(ProbeConstants, probe_max_distance) == 208, "probes_shared.h's probe_max_distance");
static_assert(offsetof(ProbeConstants, bounce_flags) == 248, "probes_shared.h's bounce_flags");
static_assert(offsetof(ProbeConstants, glow_count) == 252, "probes_shared.h's glow_count");
constexpr uint32_t kConstantSlots = 256;  // a ring of 256-byte slots, mapped for good (frames in flight use a few)

// The root signature's parameters (probes.hlsl's registers).
enum Param : UINT {
  kDepth = 0,
  kGBufferA,
  kGBufferB,
  kB,
  kTlas,
  kRecords,
  kUvSoup,
  kMasks,
  kAlbedoRecords,
  kAlbedoTiles,
  kSectionAlbedo,
  kSoup,
  kSkyLevel,
  kView,
  kConstants,
  kOut,
  kRays,
  kIrradiance,
  kDistance,
  kState,
  kProbeConstants,
  kFit,
  kLamps,
  kScreen,
  kVelocity,
};

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_trace = nullptr;
ID3D12PipelineState* g_blend = nullptr;
ID3D12PipelineState* g_rooms = nullptr;
ID3D12PipelineState* g_sample = nullptr;
ID3D12PipelineState* g_bounce_clear = nullptr;  // the bounce cache's passes (probes.hlsl)
ID3D12PipelineState* g_bounce_begin = nullptr;
ID3D12PipelineState* g_bounce_list = nullptr;
ID3D12PipelineState* g_bounce_update = nullptr;
ID3D12PipelineState* g_bounce_emissive = nullptr;
ID3D12PipelineState* g_moving_update = nullptr;     // the light on what moves (moving_cells.hlsli)
uint32_t g_bounce_flags = 0;                        // the next RecordTrace's bounce_flags
constexpr uint32_t kBounceTestBits = 127u | 1024u;  // SetBounceTest's: bounce_flags bits 2-8 and 12
uint32_t g_bounce_test = 0;
uint32_t g_path_rays = 0;                           // tests: the environment's rays a pixel, 0 by the quality
uint32_t g_scenery_pairs = 1;                       // SetSceneryPairs
bool g_bounce_cleared = false;                      // the cache's slots cleared since Initialize
ID3D12PipelineState* g_pixel = nullptr;             // the RR form's PixelLight, into B (two traced hits)
ID3D12PipelineState* g_pixel_accumulate = nullptr;  // ... into Out (the tests')
ID3D12PipelineState* g_pixel1 = nullptr;            // ... one traced hit
ID3D12PipelineState* g_pixel1_accumulate = nullptr;
ID3D12PipelineState* g_pixel_begin = nullptr;  // zeroes the compacted character/detail list count
ID3D12PipelineState* g_pixel_extra = nullptr;  // pass 2 on compacted character/detail pixels (two hits)
ID3D12PipelineState* g_pixel_extra1 = nullptr;
ID3D12PipelineState* g_pixel_cached = nullptr;
ID3D12PipelineState* g_path_base = nullptr;   // Software-SER pass 1: full-res SHaRC diffuse + 2-queue compact
ID3D12PipelineState* g_path_pairs = nullptr;  // the same with one ray for two pixels (SetSceneryPairs)
ID3D12PipelineState* g_path_spec = nullptr;   // Software-SER pass 2a: compacted direct-lit glossy/mirror specular
ID3D12PipelineState* g_path_char = nullptr;   // Software-SER pass 2b: compacted characters (2 diff + 1-2 spec)
ID3D12PipelineState* g_path_glow = nullptr;   // pass 3 (R4): the glow lights' samples (PathGlow), a pixel a lane
ID3D12PipelineState* g_pixel_tag = nullptr;   // tests only (RecordPixelTag)
// The pixel passes' lists (pixel_lists.hlsli): their counts (16 bytes), the glow samples' counts (R4), then room for
// g_lists_pixels words.
std::mutex g_lists_mutex;
ID3D12Resource* g_lists = nullptr;
struct RetiredLists {
  ID3D12Resource* res;
  uint64_t tick;
};
std::vector<RetiredLists> g_lists_old;
uint64_t g_lists_tick = 0;
constexpr uint64_t kListsRetireTicks = 32;
uint64_t g_lists_pixels = 0;
constexpr uint64_t kGlowSeenOffset = 16, kPixelListOffset = kGlowSeenOffset + FF7RT_GLOW_SEEN_BYTES;

void DrainRetiredListsLocked() {
  size_t keep = 0;
  for (size_t i = 0; i < g_lists_old.size(); ++i) {
    if (g_lists_tick - g_lists_old[i].tick >= kListsRetireTicks) compute::Release(g_lists_old[i].res);
    else g_lists_old[keep++] = g_lists_old[i];
  }
  g_lists_old.resize(keep);
}
ID3D12PipelineState* g_sample_accumulate = nullptr;
ID3D12Resource* g_rays = nullptr;
ID3D12Resource* g_irradiance = nullptr;
ID3D12Resource* g_distance = nullptr;
ID3D12Resource* g_state = nullptr;
// The health block's ring (probes.hpp, Health): kHealthSlots copies mapped for good, each its stamp's frame and the
// frames since the copy before it; the frame BounceBegin stamped last (~0u: none since the cache was cleared).
constexpr uint32_t kHealthSlots = 8;
ID3D12Resource* g_health = nullptr;
const uint8_t* g_health_mapped = nullptr;
uint32_t g_health_frames[kHealthSlots] = {}, g_health_spans[kHealthSlots] = {};
uint64_t g_health_records = 0, g_health_read = 0;
uint32_t g_health_stamped = ~0u;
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
// Stage 7 item 6: the glow lights' boxes after them, from FF7RT_GLOW_BOXES_AT, then the glow lights from
// FF7RT_GLOW_LIGHTS_AT and their tree (its pairs of children 64-byte aligned: glow_shared.h).
static_assert(FF7RT_GLOW_BOXES_AT == uint64_t{lamps::kMaxGiven} * sizeof(lamps::Lamp) + lamps::kGridMaxBytes,
              "glow_shared.h's FF7RT_GLOW_BOXES_AT");
static_assert(FF7RT_GLOW_BOXES_AT % 16 == 0 && FF7RT_GLOW_LIGHTS_AT % 64 == 32, "glow_shared.h's offsets");
constexpr uint64_t kLampSlotBytes =
    FF7RT_GLOW_LIGHTS_AT + uint64_t{FF7RT_GLOW_MAX_LIGHTS} * sizeof(lamps::Lamp) + FF7RT_GLOW_TREE_MAX_BYTES;
ID3D12Resource* g_lamps_video = nullptr;    // the copies (a default heap; COMMON between blocks)
uint64_t g_lamps_pending[kLampSlots] = {};  // the bytes UploadLamps wrote into a slot since its copy (0: none)
bool g_lamps_lifted[kLampSlots] = {};       // whether some of a slot's have a light beside their own (lamp_light.hlsli)
std::vector<uint8_t> g_grid;                // UploadLamps's grid, built here first
uint32_t g_constants_next = 0;
D3D12_GPU_VIRTUAL_ADDRESS g_constants_last = 0;  // the last update's constants (the blend's and the sampling's)
uint32_t g_glow_count_last = 0;                  // their glow lights (the glow pass runs where there are some)
D3D12_GPU_VIRTUAL_ADDRESS g_lamps_last = 0;      // ... and its lamps (lamps::Upload's; 0: none)
uint32_t g_lamps_count_last = 0;
uint32_t g_updated_last = 0, g_rays_last = 0;  // the last update's probes and rays a probe (the blend's)
uint32_t g_max_updated = 0, g_max_rays = 0;
// RecordUpdateAsked's pass, the number of frames left, the frame that seeded its first rotation and the
// last regular update's constants.
ID3D12PipelineState* g_asked = nullptr;
uint32_t g_asked_left = 0, g_asked_frame = 0;
ProbeConstants g_constants_kept = {};
// Probes build 7: the sun as last given, and the frames left during which every texel takes the base hysteresis after
// a change of it (its colour by more than 2%, its direction by more than half a degree). The first frame after
// Initialize only notes the sun (fresh probes learn at the running mean's pace anyway).
constexpr uint32_t kResponsiveFrames = 640;  // about build 6's time to 90% of a change for the 4 and 16 m probes
// Beyond a quarter of its light or three degrees from one frame to the next it is another sun: every texel starts
// again.
constexpr float kOtherSun = 0.25f, kOtherSunFacing = 0.9986f;
constexpr uint32_t kGrownFrames = 320;  // the same after new parts of the scene came (SceneGrew): the 1 m probes'
bool g_sun_noted = false;
float g_sun_color[3] = {}, g_to_sun[3] = {};
uint32_t g_responsive_left = 0;
// What the probes' light is made by (kLightBy), and how often it changed, or LightChanged said so: each probe then
// starts its means again (probes.hlsl).
constexpr uint32_t kLightBy = kOneBounce;
uint32_t g_light_by = 0, g_light_changes = 0;
uint32_t g_growths = 0;     // how often more of the scene came (SceneGrew)
uint32_t g_shots = 0;       // the camera's cuts so far that changed the lamps (NewShot)
int g_origin_last[3] = {};  // the last RecordTrace's nearest cascade
// The part of the world that a cut's first frame is for (NewShot; none: its low side over its high), and whether the
// updates being recorded are that frame's (RecordUpdateAtOnce).
struct Part {
  float low[3] = {1, 1, 1}, high[3] = {};
  bool only = false, glows = false;
} g_part;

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
  // (One slot for what a pass alone reads: the motion vectors, or G-buffer D.)
  for (const D3D12_GPU_DESCRIPTOR_HANDLE only : {in.velocity, in.gbuffer_d, in.gbuffer_a}) {
    if (only.ptr == 0) continue;
    list->SetComputeRootDescriptorTable(kVelocity, only);
    break;
  }
  const D3D12_GPU_VIRTUAL_ADDRESS views[9] = {in.tlas,           in.records,        in.uv_soup,
                                              in.masks,          in.albedo_records, in.albedo_tiles,
                                              in.section_albedo, in.soup,           in.sky_level};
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
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 8));   // the scene's fit (scene_fit.hpp)
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 12));  // the lamps (lamps.hlsli)
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 9));   // the screen probes' (screen_probes.hpp)
  params.push_back(compute::RootTable(&velocity_range));
  g_root = compute::MakeRootSignature(device, params, "the probes'", error);
  if (g_root == nullptr) return false;
  g_trace = compute::MakePipeline(device, g_root, kProbeTrace, sizeof(kProbeTrace), "the probes' rays", error);
  if (g_trace == nullptr) return false;
  g_blend = compute::MakePipeline(device, g_root, kProbeBlend, sizeof(kProbeBlend), "the probes' blend", error);
  if (g_blend == nullptr) return false;
  g_rooms =
      compute::MakePipeline(device, g_root, kProbeRooms, sizeof(kProbeRooms), "the cells between the probes", error);
  if (g_rooms == nullptr) return false;
  g_asked =
      compute::MakePipeline(device, g_root, kProbeAsked, sizeof(kProbeAsked), "the probes the picture asks", error);
  if (g_asked == nullptr) return false;
  g_sample = compute::MakePipeline(device, g_root, kProbeSample, sizeof(kProbeSample), "the probes' light", error);
  if (g_sample == nullptr) return false;
  g_pixel = compute::MakePipeline(device, g_root, kProbePixel, sizeof(kProbePixel), "each pixel's own light", error);
  g_pixel1 = compute::MakePipeline(device, g_root, kProbePixel1, sizeof(kProbePixel1),
                                   "each pixel's own light, one hit", error);
  g_pixel_begin = compute::MakePipeline(device, g_root, kProbePixelBegin, sizeof(kProbePixelBegin),
                                        "each pixel's own light's list start", error);
  g_pixel_extra = compute::MakePipeline(device, g_root, kProbePixelExtra, sizeof(kProbePixelExtra),
                                        "each pixel's own light, compacted extras", error);
  g_pixel_cached = compute::MakePipeline(device, g_root, kProbePixelCached, sizeof(kProbePixelCached),
                                         "the characters' own light", error);
  g_pixel_extra1 = compute::MakePipeline(device, g_root, kProbePixelExtra1, sizeof(kProbePixelExtra1),
                                         "each pixel's own light, compacted extras one hit", error);
#ifdef FF7RT_TEST_SHADERS
  g_pixel_accumulate = compute::MakePipeline(device, g_root, kProbePixelAccumulate, sizeof(kProbePixelAccumulate),
                                             "each pixel's own light (tests' form)", error);
  g_pixel1_accumulate = compute::MakePipeline(device, g_root, kProbePixel1Accumulate, sizeof(kProbePixel1Accumulate),
                                              "each pixel's own light, one hit (tests' form)", error);
  if (g_pixel_accumulate == nullptr || g_pixel1_accumulate == nullptr) return false;
#endif
  if (g_pixel == nullptr || g_pixel1 == nullptr || g_pixel_begin == nullptr || g_pixel_extra == nullptr ||
      g_pixel_extra1 == nullptr || g_pixel_cached == nullptr)
    return false;
#ifdef FF7RT_TEST_SHADERS
  g_sample_accumulate = compute::MakePipeline(device, g_root, kProbeSampleAccumulate, sizeof(kProbeSampleAccumulate),
                                              "the probes' light (tests' form)", error);
  if (g_sample_accumulate == nullptr) return false;
#endif
  g_bounce_clear =
      compute::MakePipeline(device, g_root, kBounceClear, sizeof(kBounceClear), "the bounce cache's clear", error);
  g_bounce_begin =
      compute::MakePipeline(device, g_root, kBounceBegin, sizeof(kBounceBegin), "the bounce cache's start", error);
  g_bounce_list =
      compute::MakePipeline(device, g_root, kBounceList, sizeof(kBounceList), "the bounce cache's list", error);
  g_bounce_update =
      compute::MakePipeline(device, g_root, kBounceUpdate, sizeof(kBounceUpdate), "the bounce cache's rays", error);
  g_bounce_emissive = compute::MakePipeline(device, g_root, kBounceEmissive, sizeof(kBounceEmissive),
                                            "the bounce cache's emissive injection", error);
  g_moving_update =
      compute::MakePipeline(device, g_root, kMovingUpdate, sizeof(kMovingUpdate), "the light on what moves", error);
  if (g_bounce_clear == nullptr || g_bounce_begin == nullptr || g_bounce_list == nullptr ||
      g_bounce_update == nullptr || g_bounce_emissive == nullptr || g_moving_update == nullptr)
    return false;
  g_path_base = compute::MakePipeline(device, g_root, kPathIndirectBase, sizeof(kPathIndirectBase),
                                      "path-traced indirect base (full-res SHaRC + SER compact)", error);
  g_path_pairs = compute::MakePipeline(device, g_root, kPathIndirectPairs, sizeof(kPathIndirectPairs),
                                       "path-traced indirect base, a ray for two pixels", error);
  g_path_spec = compute::MakePipeline(device, g_root, kPathIndirectSpec, sizeof(kPathIndirectSpec),
                                      "path-traced indirect direct-lit glossy/mirror specular", error);
  g_path_char = compute::MakePipeline(device, g_root, kPathIndirectChar, sizeof(kPathIndirectChar),
                                      "path-traced indirect characters", error);
  g_path_glow =
      compute::MakePipeline(device, g_root, kPathGlow, sizeof(kPathGlow), "path-traced glow lights' samples", error);
  if (g_path_base == nullptr || g_path_pairs == nullptr || g_path_spec == nullptr || g_path_char == nullptr ||
      g_path_glow == nullptr)
    return false;
  g_max_updated = max_updated;
  g_max_rays = std::min(max_rays, kMaxRays);
  const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  g_rays = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT,
                               uint64_t{max_updated} * (g_max_rays + kFixedRays) * kRayBytes, uav,
                               D3D12_RESOURCE_STATE_COMMON);
  // The irradiance maps, then each probe's texels' moments and the shape of its light (probes_common.hlsli,
  // kTexelMoments and kLightShapes; from the same kDims).
  g_irradiance = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT,
                                     uint64_t{kProbes} * (kIrradianceBytes + kMomentsBytes + kShapeBytes), uav,
                                     D3D12_RESOURCE_STATE_COMMON);
  g_distance = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kProbes} * kDistanceBytes, uav,
                                   D3D12_RESOURCE_STATE_COMMON);
  // The probes' states, then the bounce cache (bounce_cache.hlsli) and the rest that probes.hpp names.
  g_state = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kRoomsAt + uint64_t{kProbes} * kRoomBytes, uav,
                                D3D12_RESOURCE_STATE_COMMON);
  g_bounce_cleared = false;
  g_health = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kHealthSlots} * kHealthBytes,
                                 D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  void* health_mapped = nullptr;
  if (g_health != nullptr && SUCCEEDED(g_health->Map(0, nullptr, &health_mapped)))
    g_health_mapped = static_cast<const uint8_t*>(health_mapped);
  g_health_records = g_health_read = 0;
  g_health_stamped = ~0u;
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
    g_lamps = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, kLampSlots * kLampSlotBytes, D3D12_RESOURCE_FLAG_NONE,
                                  D3D12_RESOURCE_STATE_GENERIC_READ);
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
  g_glow_count_last = 0;
  g_lamps_last = 0;
  g_lamps_count_last = 0;
  g_updated_last = g_rays_last = 0;
  g_asked_left = kAskedFrames + 1;
  g_sun_noted = false;
  g_responsive_left = 0;
  g_light_by = g_light_changes = 0;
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
  for (IUnknown* p : {static_cast<IUnknown*>(g_trace),        static_cast<IUnknown*>(g_blend),
                      static_cast<IUnknown*>(g_sample),       static_cast<IUnknown*>(g_sample_accumulate),
                      static_cast<IUnknown*>(g_pixel),        static_cast<IUnknown*>(g_pixel_accumulate),
                      static_cast<IUnknown*>(g_pixel1),       static_cast<IUnknown*>(g_pixel1_accumulate),
                      static_cast<IUnknown*>(g_pixel_begin),  static_cast<IUnknown*>(g_pixel_extra),
                      static_cast<IUnknown*>(g_pixel_cached), static_cast<IUnknown*>(g_pixel_extra1),
                      static_cast<IUnknown*>(g_path_base),    static_cast<IUnknown*>(g_path_pairs),
                      static_cast<IUnknown*>(g_path_spec),    static_cast<IUnknown*>(g_path_char),
                      static_cast<IUnknown*>(g_path_glow),    static_cast<IUnknown*>(g_root),
                      static_cast<IUnknown*>(g_rays),         static_cast<IUnknown*>(g_irradiance),
                      static_cast<IUnknown*>(g_distance),     static_cast<IUnknown*>(g_state),
                      static_cast<IUnknown*>(g_constants),    static_cast<IUnknown*>(g_lamps),
                      static_cast<IUnknown*>(g_lamps_video),  static_cast<IUnknown*>(g_asked),
                      static_cast<IUnknown*>(g_rooms)})
    compute::Release(p);
  g_asked = g_rooms = nullptr;
  g_trace = g_blend = g_sample = g_sample_accumulate = g_pixel = g_pixel_accumulate = g_pixel1 = g_pixel1_accumulate =
      g_pixel_begin = g_pixel_extra = g_pixel_extra1 = g_pixel_cached = g_path_base = g_path_pairs = g_path_spec =
          g_path_char = g_path_glow = nullptr;
  compute::Release(g_pixel_tag);
  g_pixel_tag = nullptr;
  for (IUnknown* p : {static_cast<IUnknown*>(g_bounce_clear), static_cast<IUnknown*>(g_bounce_begin),
                      static_cast<IUnknown*>(g_bounce_list), static_cast<IUnknown*>(g_bounce_update),
                      static_cast<IUnknown*>(g_bounce_emissive), static_cast<IUnknown*>(g_moving_update)})
    compute::Release(p);
  g_bounce_clear = g_bounce_begin = g_bounce_list = g_bounce_update = g_bounce_emissive = g_moving_update = nullptr;
  g_bounce_cleared = false;
  if (g_health != nullptr && g_health_mapped != nullptr) g_health->Unmap(0, nullptr);
  compute::Release(g_health);
  g_health = nullptr;
  g_health_mapped = nullptr;
  {
    std::lock_guard lock(g_lists_mutex);
    compute::Release(g_lists);
    g_lists = nullptr;
    for (const RetiredLists& r : g_lists_old) compute::Release(r.res);
    g_lists_old.clear();
    g_lists_pixels = 0;
    g_lists_tick = 0;
  }
  g_root = nullptr;
  g_rays = g_irradiance = g_distance = g_state = g_constants = g_lamps = g_lamps_video = nullptr;
  g_constants_last = 0;
}

bool ready() {
  return g_trace != nullptr && g_blend != nullptr && g_sample != nullptr && g_constants_mapped != nullptr;
}

void LightChanged() {
  ++g_light_changes;
  g_asked_left = kAskedFrames + 1;
}

int NextShot() {
  return static_cast<int>((g_shots + 1) & 255u);
}
void NewShot(const float low[3], const float high[3], bool glows) {
  ++g_shots;
  g_part.glows = glows;
  memcpy(g_part.low, low, sizeof(g_part.low));
  memcpy(g_part.high, high, sizeof(g_part.high));
}

void SceneGrew() {
  g_responsive_left = std::max(g_responsive_left, kGrownFrames);
  ++g_growths;
}

D3D12_GPU_VIRTUAL_ADDRESS UploadLamps(const lamps::Lamp* lamps, uint32_t count, bool grid, lamps::GridStats* stats,
                                      const lamps::Lamp* glow, uint32_t glow_count, const void* glow_boxes,
                                      const std::vector<uint8_t>* glow_tree, uint32_t* glow_written,
                                      const float* glow_scale) {
  if (glow_written != nullptr) *glow_written = 0;
  if (lamps == nullptr) count = 0;
  // (A tree over other lights than these, or more than the slot holds: none given.)
  if (glow_count == 0 || glow == nullptr || glow_boxes == nullptr || glow_tree == nullptr ||
      glow_count > FF7RT_GLOW_MAX_LIGHTS || glow_tree->size() != (2 * size_t{glow_count} - 1) * FF7RT_GLOW_NODE_BYTES)
    glow_count = 0;
  if (stats != nullptr) *stats = lamps::GridStats{};
  if (g_lamps_mapped == nullptr || (count == 0 && glow_count == 0)) return 0;
  lamps::GridStats made;
  const uint32_t slot = g_lamps_next;
  g_lamps_next = (g_lamps_next + 1) % kLampSlots;
  count = std::min(count, lamps::kMaxGiven);
  uint8_t* at = g_lamps_mapped + slot * kLampSlotBytes;
  if (count != 0) memcpy(at, lamps, count * sizeof(lamps::Lamp));
  g_grid.clear();
  if (grid) {
    lamps::BuildGrid(lamps, count, &g_grid, &made);
  } else {
    g_grid.resize(lamps::kGridHeaderBytes, 0);  // no cells: every lamp tested
  }
  memcpy(at + count * sizeof(lamps::Lamp), g_grid.data(), g_grid.size());
  g_lamps_lifted[slot] = made.most_lifted != 0;
  uint64_t written = count * sizeof(lamps::Lamp) + g_grid.size();
  if (glow_count != 0) {
    memcpy(at + FF7RT_GLOW_BOXES_AT, glow_boxes, size_t{glow_count} * FF7RT_GLOW_BOX_BYTES);
    memcpy(at + FF7RT_GLOW_LIGHTS_AT, glow, glow_count * sizeof(lamps::Lamp));
    for (uint32_t i = 0; i < glow_count; ++i) {  // (the learned factor over the reach: glow_shared.h)
      const float scale = glow_scale != nullptr ? glow_scale[i] : 1.0f;
      memcpy(at + FF7RT_GLOW_LIGHTS_AT + i * sizeof(lamps::Lamp) + offsetof(lamps::Lamp, inv_radius), &scale, 4);
    }
    memcpy(at + FF7RT_GLOW_LIGHTS_AT + glow_count * sizeof(lamps::Lamp), glow_tree->data(), glow_tree->size());
    written = FF7RT_GLOW_LIGHTS_AT + glow_count * sizeof(lamps::Lamp) + glow_tree->size();
    if (glow_written != nullptr) *glow_written = glow_count;
  }
  if (stats != nullptr) *stats = made;
  if (g_lamps_video != nullptr) g_lamps_pending[slot] = written;
  return g_lamps->GetGPUVirtualAddress() + slot * kLampSlotBytes;
}

void SetLampsMemory(LampsMemory asked) {
  g_lamps_asked = asked;
}
LampsMemory LampsWhere() {
  return g_lamps_where;
}

ID3D12Resource* IrradianceBuffer() {
  return g_irradiance;
}
ID3D12Resource* StateBuffer() {
  return g_state;
}
ID3D12Resource* RaysBuffer() {
  return g_rays;
}
ID3D12Resource* DistanceBuffer() {
  return g_distance;
}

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

// The upload ring's slot that `address` is in, kLampSlots where it is outside the ring.
uint64_t LampSlotOf(D3D12_GPU_VIRTUAL_ADDRESS address) {
  const D3D12_GPU_VIRTUAL_ADDRESS base = g_lamps != nullptr ? g_lamps->GetGPUVirtualAddress() : 0;
  if (base == 0 || address < base) return kLampSlots;
  return std::min<uint64_t>((address - base) / kLampSlotBytes, kLampSlots);
}

// Build 65: the copy in video memory of the upload ring's slot at `address`, made in `list` (in a probes block) if
// UploadLamps wrote the slot since its last copy; an address outside the ring as it is. The copy holds until the
// slot is written again, so the passes after the trace (the pixel light, the screen probes, the reflections) and
// later frames given the same slot (the tests) read it.
D3D12_GPU_VIRTUAL_ADDRESS CopiedLamps(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS address) {
  const uint64_t slot = LampSlotOf(address), slot_at = slot * kLampSlotBytes;
  if (g_lamps_video == nullptr || slot == kLampSlots) return address;
  uint64_t& pending = g_lamps_pending[slot];
  if (pending != 0) {
    compute::Transition(list, g_lamps_video, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(g_lamps_video, slot_at, g_lamps, slot_at, pending);
    compute::Transition(list, g_lamps_video, D3D12_RESOURCE_STATE_COPY_DEST,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    pending = 0;
  }
  return g_lamps_video->GetGPUVirtualAddress() + (address - g_lamps->GetGPUVirtualAddress());
}

}  // namespace

// The cells of a cascade that an update is for (probes_shared.h's part_first): all of them, or those within a spacing
// of the part.
static void PartOf(const int origin[3], float spacing, uint32_t* first, uint32_t* last) {
  *first = 0, *last = 0x00FFFFFF;
  if (!g_part.only) return;
  *last = 1u << 24;
  for (int a = 0; a < 3; ++a) {
    const float most = static_cast<float>(kDims[a] - 1), from = static_cast<float>(origin[a]);
    const float low = std::max(std::ceil(g_part.low[a] / spacing - 1) - from, 0.0f);
    const float high = std::min(std::floor(g_part.high[a] / spacing + 1) - from, most);
    if (!(low <= high)) {  // none of them
      *first = 0x00FFFFFF, *last = 1u << 24;
      return;
    }
    *first |= static_cast<uint32_t>(low) << (8 * a);
    *last |= static_cast<uint32_t>(high) << (8 * a);
  }
}

// A pass's constants, in the ring's next slot.
static D3D12_GPU_VIRTUAL_ADDRESS PutConstants(const ProbeConstants& k) {
  const uint64_t slot = g_constants_next;
  g_constants_next = (g_constants_next + 1) % kConstantSlots;
  memcpy(g_constants_mapped + slot * 256, &k, sizeof(k));
  return g_constants->GetGPUVirtualAddress() + slot * 256;
}

void RecordTrace(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3], uint32_t frame,
                 const Settings& settings, D3D12_GPU_VIRTUAL_ADDRESS lamps, uint32_t lamp_count, uint32_t glow_count) {
  if (!ready() || in.fit == 0) return;
  ProbeConstants k = {};
  int origins[kCascades][3];
  Place(camera, origins);
  memcpy(g_origin_last, origins[0], sizeof(g_origin_last));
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
    PartOf(origins[c], kSpacing[c], &cc.part_first, &cc.part_last);
    first += cc.update_count;
  }
  Rotation(frame, k.rotation);
  k.hysteresis = settings.hysteresis;
  k.rays = std::min(settings.rays, g_max_rays);
  k.updated = std::min(first, g_max_updated);
  k.probe_flags = (settings.one_bounce ? kOneBounce : 0) | (settings.sample_mode == 1 ? kAllProbes : 0) |
                  (settings.sample_mode == 2 ? kShowBehind : 0) | (settings.sample_mode == 3 ? kShowOff : 0) |
                  (settings.adaptive_hysteresis ? kAdaptive : 0) | (settings.level_map ? kLevelMap : 0) |
                  (settings.capture_tests & 63u) << kCaptureTestsShift | (settings.day_part & 3u) << kDayPartShift;
  k.probe_flags |= static_cast<uint32_t>(std::clamp(settings.hair_lets, 0.0f, 1.0f) * 255.0f + 0.5f) << kHairLetsShift;
  k.probe_flags |= static_cast<uint32_t>(std::clamp(settings.bounced_level * kBouncedLevelSteps + 0.5f, 0.0f, 255.0f))
                   << kBouncedLevelShift;
  if (const uint64_t slot = LampSlotOf(lamps); slot != kLampSlots && g_lamps_lifted[slot])
    k.probe_flags |= kLampsLifted;
  k.probe_max_distance = settings.max_distance;
  memcpy(k.centre, camera, sizeof(k.centre));
  k.normal_lift = settings.normal_lift;
  k.view_lift = settings.view_lift;
  k.lamp_count = lamps != 0 ? std::min(lamp_count, lamps::kMaxGiven) : 0;
  k.glow_count = lamps != 0 ? std::min<uint32_t>(glow_count, FF7RT_GLOW_MAX_LIGHTS) : 0;
  k.too_near = settings.too_near;
  k.behind_margin = settings.behind_margin;
  k.bounce_flags = g_bounce_flags;
  {
    const auto luminance = [](const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
    float sun[3];
    for (int i = 0; i < 3; ++i) sun[i] = in.sun_color[i] * settings.sun_within;
    if (g_sun_noted) {
      const float before = luminance(g_sun_color), now = luminance(sun);
      float color_change = 0;
      for (int i = 0; i < 3; ++i)
        color_change = std::max(color_change, std::fabs(sun[i] - g_sun_color[i]) / std::max(before, 1e-3f));
      const float facing = in.to_sun[0] * g_to_sun[0] + in.to_sun[1] * g_to_sun[1] + in.to_sun[2] * g_to_sun[2];
      if (color_change > 0.02f || std::fabs(now - before) > 0.02f * std::max(before, 1e-3f) || facing < 0.99996f)
        g_responsive_left = kResponsiveFrames;
      if (color_change > kOtherSun || facing < kOtherSunFacing) LightChanged();
    }
    if (!g_sun_noted || g_responsive_left == kResponsiveFrames) {
      memcpy(g_sun_color, sun, sizeof(g_sun_color));
      memcpy(g_to_sun, in.to_sun, sizeof(g_to_sun));
      g_sun_noted = true;
    }
    if ((k.probe_flags & kLightBy) != g_light_by) LightChanged();
    g_light_by = k.probe_flags & kLightBy;
    k.responsive = (g_responsive_left > 0 ? 1u : 0u) | (g_part.only && g_part.glows ? kGlowsChanged : 0u) |
                   (g_light_changes & 255u) << 8 | (g_growths & 255u) << 16 | (g_shots & 255u) << kShotShift;
    if (g_responsive_left > 0) --g_responsive_left;
  }
  g_lamps_last = lamps != 0 ? CopiedLamps(list, lamps) : 0;  // build 65: its copy, where the lamps are copied
  g_lamps_count_last = k.lamp_count;
  g_constants_last = PutConstants(k);
  g_constants_kept = k;
  g_glow_count_last = k.glow_count;
  g_updated_last = k.updated;
  g_rays_last = k.rays;
  if (k.updated == 0 || k.rays == 0) return;
  Bind(list, in, g_constants_last, 0);
  list->SetPipelineState(g_trace);
  list->Dispatch((k.rays + kFixedRays + 63) / 64, k.updated, 1);  // a row of groups a probe (probes.hlsl, Trace)
  compute::UavBarrier(list);
}

void SetBounceCache(bool on, bool now, bool age_by_frame) {
  g_bounce_flags = on ? (1u | (age_by_frame ? 2u : 0u) | (g_bounce_test << 2)) : 0u;
  if (now && g_constants_last != 0 && g_constants_mapped != nullptr) {
    const uint64_t slot = (g_constants_last - g_constants->GetGPUVirtualAddress()) / 256;
    memcpy(g_constants_mapped + slot * 256 + offsetof(ProbeConstants, bounce_flags), &g_bounce_flags, 4);
  }
}

bool BounceCacheOn() {
  return (g_bounce_flags & 1u) != 0;
}

void SetBounceTest(uint32_t bits) {
  g_bounce_test = bits & kBounceTestBits;
  if (g_bounce_flags != 0) g_bounce_flags = (g_bounce_flags & ~(kBounceTestBits << 2)) | (g_bounce_test << 2);
}

void SetPathRays(uint32_t rays) {
  g_path_rays = std::min(rays, 8u);
}

void SetSceneryPairs(uint32_t pairs) {
  g_scenery_pairs = std::min(pairs, 2u);
}

// bounce_cache.hlsli's kBounceCountAt: after the probes' states, the slots' keys, frames, points, lights, next lights
// and list (44 B per slot; kBounceEmissiveAt sits after the 16 B count/clock header).
uint64_t BounceCountOffset() {
  return uint64_t{kProbes} * kStateBytes + uint64_t{kBounceSlots} * 44;
}

bool ReadHealth(Health* out) {
  if (g_health_mapped == nullptr) return false;
  // The records still in the ring, oldest first: the GPU finishes them in order, so the first not stamped with its
  // frame is not done and nor is any after it.
  if (g_health_records > kHealthSlots && g_health_read < g_health_records - kHealthSlots)
    g_health_read = g_health_records - kHealthSlots;
  if (g_health_read >= g_health_records) return false;
  const uint32_t slot = static_cast<uint32_t>(g_health_read % kHealthSlots);
  uint32_t u[32];
  static_assert(sizeof(u) == kHealthBytes, "probes_common.hlsli's health block");
  memcpy(u, g_health_mapped + uint64_t{slot} * kHealthBytes, sizeof(u));
  if (u[0] != (0x10000u | g_health_frames[slot])) return false;
  const auto f = [&](int i) {
    float v;
    memcpy(&v, &u[i], 4);
    return v;
  };
  Health h;  // (the words: probes_common.hlsli's kHealth...)
  h.frame = g_health_frames[slot];
  h.frames = g_health_spans[slot];
  h.cells = u[1];
  h.cells_jumped = u[2];
  h.cell_most = f(3);
  h.direct_most = f(4);
  h.bounced_most = f(5);
  h.unfinite = u[6];
  h.visited = u[7];
  h.injected = u[8];
  h.injected_capped = u[9];
  h.pixels = u[10];
  h.pixels_bright = u[11];
  h.pixel_most = f(13);
  h.glow_bright = u[14];
  h.pixels_ours = u[16];
  h.bake_most = f(17);
  h.glow_most = f(18);
  h.emission_most = f(19);
  h.pre_exposure = f(20);
  h.pixel_sum = u[21] / 2.0;
  h.bake_sum = u[22] / 2.0;
  h.glow_sum = u[24] / 2.0;
  h.lamps_most = f(25);
  h.glows_most = f(26);
  *out = h;
  ++g_health_read;
  return true;
}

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
  // The health block of the frame BounceBegin stamped last, copied back before this frame's clears it.
  if (g_health_mapped != nullptr && g_health_stamped != ~0u) {
    const uint32_t slot = static_cast<uint32_t>(g_health_records % kHealthSlots);
    compute::Transition(list, g_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(g_health, uint64_t{slot} * kHealthBytes, g_state,
                           BounceCountOffset() + 16 + uint64_t{kBounceSlots} * 8, kHealthBytes);
    compute::Transition(list, g_state, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    g_health_frames[slot] = g_health_stamped & 0xFFFFu;
    g_health_spans[slot] = (in.frame - g_health_stamped) & 0xFFFFu;
    ++g_health_records;
  }
  g_health_stamped = in.frame;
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

// What the cells between the probes keep of them, for `count` probes updated just now (probes.hlsl, Rooms), with those
// probes' constants bound.
static void RecordRooms(ID3D12GraphicsCommandList* list, uint32_t count) {
  list->SetPipelineState(g_rooms);
  list->Dispatch((count + 63) / 64, 1, 1);
  compute::UavBarrier(list);
}

void RecordBlend(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, void (*before_rooms)(void*),
                 void* context) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || g_updated_last == 0 || g_rays_last == 0) return;
  Bind(list, in, g_constants_last, 0);
  list->SetPipelineState(g_blend);
  list->Dispatch(g_updated_last, 1, 1);
  compute::UavBarrier(list);
  if (before_rooms != nullptr) before_rooms(context);
  if (!g_part.only) RecordRooms(list, g_updated_last);
}

void RecordUpdate(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3], uint32_t frame,
                  const Settings& settings, D3D12_GPU_VIRTUAL_ADDRESS lamps, uint32_t lamp_count, uint32_t glow_count) {
  RecordTrace(list, in, camera, frame, settings, lamps, lamp_count, glow_count);
  RecordBlend(list, in);
}

bool Elsewhere(const float camera[3]) {
  int origins[kCascades][3];
  Place(camera, origins);
  for (int a = 0; a < 3; ++a)
    if (std::abs(origins[0][a] - g_origin_last[a]) >= kDims[a] / 4) return true;
  return false;
}

void RecordUpdateAtOnce(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3],
                        uint32_t frame, Settings settings, D3D12_GPU_VIRTUAL_ADDRESS lamps, uint32_t lamp_count,
                        uint32_t glow_count) {
  constexpr uint32_t kRounds = 8, kApart = 8191;  // (one less than a multiple of kRounds: each round the next eighth)
  std::fill(std::begin(settings.periods), std::end(settings.periods), kRounds);
  g_part.only = true;
  for (uint32_t round = kRounds; round-- > 0;)
    RecordUpdate(list, in, camera, frame + round * kApart, settings, lamps, lamp_count, glow_count);
  g_part = {};
  g_asked_left = kAskedFrames + 1;
  if (!ready() || in.fit == 0 || g_constants_last == 0) return;
  ProbeConstants every = g_constants_kept;  // (the cells once, all of them, now that the last eighth is there too)
  for (uint32_t c = 0; c < kCascades; ++c) {
    CascadeConstants& cc = every.cascades[c];
    cc.update_first = c * kProbesPerCascade, cc.update_count = kProbesPerCascade;
    cc.period = 1, cc.phase = 0;
    cc.part_first = 0, cc.part_last = 0x00FFFFFF;
  }
  every.updated = kProbes;
  Bind(list, in, PutConstants(every), 0);
  RecordRooms(list, kProbes);
}

void RecordUpdateAsked(ID3D12GraphicsCommandList* list, const gi::LightInputs& in) {
  if (g_asked_left == 0 || !ready() || in.fit == 0 || g_constants_last == 0 || in.depth.ptr == 0 || in.width == 0 ||
      in.height == 0)
    return;
  const uint32_t since = kAskedFrames + 1 - g_asked_left;
  if (since == 0) g_asked_frame = in.frame;
  const uint32_t rounds = since == 0 ? kAskedAtOnce : 1;
  --g_asked_left;
  ProbeConstants k = g_constants_kept;
  for (CascadeConstants& c : k.cascades) c.part_first = 0, c.part_last = 0x00FFFFFF;
  k.probe_flags |= kAskedAlone;
  k.rays = kMaxRays;
  k.updated = 0;  // (the list emptied)
  Bind(list, in, PutConstants(k), 0);
  list->SetPipelineState(g_asked);
  constexpr UINT kClearedByGroup = 64 * 16;  // bytes (probes.hlsl, Asked)
  list->Dispatch(static_cast<UINT>((16 + kProbes / 8 + kClearedByGroup - 1) / kClearedByGroup), 1, 1);
  compute::UavBarrier(list);
  // (No more than the rays' buffer holds.)
  k.updated = static_cast<uint32_t>(
      std::min<uint64_t>(kAskedMost, uint64_t{g_max_updated} * (g_max_rays + kFixedRays) / (k.rays + kFixedRays)));
  Bind(list, in, PutConstants(k), 0);
  constexpr uint32_t kAskedApart = 8 * 8;  // pixels a group: a pixel of every 8 x 8
  list->Dispatch((in.width + kAskedApart - 1) / kAskedApart, (in.height + kAskedApart - 1) / kAskedApart, 1);
  compute::UavBarrier(list);
  gi::LightInputs each = in;
  for (uint32_t round = 0; round < rounds; ++round) {
    each.frame = Hash(in.frame * 16 + round) & 0xFFFFu;  // each pass still picks its own lights
    // Turn the Fibonacci lattice inside one random basis per cut. Successive sets fill gaps in earlier
    // ones. tools/cut_angles.py chooses the step for the first four sets of 256, the full 19 and in between.
    const uint32_t pass = since == 0 ? round : kAskedAtOnce + since - 1;
    Rotation(Hash(g_asked_frame * 16), k.rotation);
    const float phi = static_cast<float>(pass) * (6.28318531f * 173 / 1024);
    const float co = std::cos(phi), si = std::sin(phi);
    for (auto& row : k.rotation) {
      const float x = row[0], y = row[1];
      row[0] = co * x + si * y;
      row[1] = co * y - si * x;
    }
    Bind(list, each, PutConstants(k), 0);
    list->SetPipelineState(g_trace);
    list->Dispatch((k.rays + kFixedRays + 63) / 64, k.updated, 1);
    compute::UavBarrier(list);
    list->SetPipelineState(g_blend);
    list->Dispatch(k.updated, 1, 1);
    compute::UavBarrier(list);
  }
  RecordRooms(list, k.updated);
}

void RecordSample(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, D3D12_GPU_VIRTUAL_ADDRESS out) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0) return;
  ID3D12PipelineState* pso = out != 0 ? g_sample_accumulate : g_sample;
  if (pso == nullptr) return;
  Bind(list, in, g_constants_last, out);
  list->SetPipelineState(pso);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
}

void RecordPixelTag(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, D3D12_GPU_VIRTUAL_ADDRESS out) {
#ifdef FF7RT_TEST_SHADERS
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
#else
  (void)list;
  (void)in;
  (void)out;
#endif
}

// The lists, with room for so many words. HLSL addresses a raw UAV in bytes through uint. A failed grow must leave the
// previous view usable without dispatching the larger view against its smaller buffer.
bool MakeLists(ID3D12GraphicsCommandList* list, uint64_t pixels) {
  if (pixels > (UINT32_MAX - kPixelListOffset) / 4) return false;
  std::lock_guard lock(g_lists_mutex);
  ++g_lists_tick;
  if (!g_lists_old.empty()) DrainRetiredListsLocked();
  if (g_lists != nullptr && pixels <= g_lists_pixels) return true;
  ID3D12Device* device = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return false;
  ID3D12Resource* made = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kPixelListOffset + pixels * 4,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  device->Release();
  if (made == nullptr) return false;
  made->SetName(L"FF7RT pixel lists");
  if (g_lists != nullptr) g_lists_old.push_back({g_lists, g_lists_tick});
  g_lists = made;
  g_lists_pixels = pixels;
  return true;
}

bool RecordPixelLight(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, uint32_t rays, uint32_t hits,
                      D3D12_GPU_VIRTUAL_ADDRESS out, uint32_t character_rays, uint32_t character_reach,
                      uint32_t details, void (*before_extra)(void*), void* context, uint32_t extra_hits,
                      bool characters_only, uint32_t diag_pass, bool cache_characters,
                      D3D12_GPU_VIRTUAL_ADDRESS reflection_buffer, uint32_t since_cut) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0) return false;
  const bool split = out == 0 && (character_rays > 1 || character_reach > 0) && (details & 2u) == 0;
  const uint64_t pixels = uint64_t{in.width} * in.height;
  if (split && !MakeLists(list, pixels)) return false;
  gi::LightInputs p = in;
  p.rays = std::max(1u, std::min(rays, 127u)) | (characters_only ? 0x80u : 0u) | (std::min(character_rays, 15u) << 8) |
           (std::min(character_reach, 7u) << 12);
  // PixelLight's detail pixels + bits 2-5 detail_rays + bit 6 + bit 7 hair the characters' + bits 16-21 diag + bits
  // 22-25 the far field's lookups + bit 26 the environment's first hop meeting the characters and props too, bit 27 the
  // characters' (build 49), bits 28-31 the characters' open directions' tests over 4 (build 49; 0: twice the far
  // field's lookups). The diag bits in one pass alone (diag_pass): the characters' pass gets its own samples_pitch.
  constexpr uint32_t kDiagBits = 0x3Fu << 16;
  p.samples_pitch = diag_pass == 2 ? details & ~kDiagBits : details;
  const uint32_t extra_details = diag_pass == 1 ? details & ~kDiagBits : details;
  // The cache path has no detail pixels. Split its character list by
  // shading model, using the same budgets as GI with reflections.
  const bool cached = split && cache_characters && (details & 3u) == 0 && (character_rays == 2 || character_rays == 4);
  if (out == 0)
    p.out_pitch = (reflection_buffer != 0 ? kSharedDepth : 0) | (cached ? kSplitSkin : 0) |
                  (cached && since_cut < 2 ? kWarmCharacters : 0);
  const auto target = out ? out : reflection_buffer ? reflection_buffer : g_rays->GetGPUVirtualAddress();
  Bind(list, p, g_constants_last, target, split ? g_lists->GetGPUVirtualAddress() : 0);
  if (split) {
    list->SetPipelineState(g_pixel_begin);
    list->Dispatch(1, 1, 1);
    compute::UavBarrier(list);
  }
  ID3D12PipelineState* pixel_pso =
      hits <= 1 ? (out != 0 ? g_pixel1_accumulate : g_pixel1) : (out != 0 ? g_pixel_accumulate : g_pixel);
  if (pixel_pso == nullptr) return false;
  list->SetPipelineState(pixel_pso);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  if (split) {
    compute::UavBarrier(list);
    if (before_extra != nullptr) before_extra(context);
    const uint32_t groups = static_cast<uint32_t>((pixels + 63) / 64);
    // The cached kernel distributes a power of two rays over each character.
    // Keep the general integrator for optional detail pixels and diagnostics.
    list->SetPipelineState(cached                                       ? g_pixel_cached
                           : (extra_hits != 0 ? extra_hits : hits) <= 1 ? g_pixel_extra1
                                                                        : g_pixel_extra);
    if (extra_details != p.samples_pitch)  // gi::PackLightConstants' word 20
      list->SetComputeRoot32BitConstant(kConstants, extra_details, 20);
    list->Dispatch(std::min(groups, kPixelExtraGroupsWide),
                   (groups + kPixelExtraGroupsWide - 1) / kPixelExtraGroupsWide, 1);
    compute::UavBarrier(list);
  }
  return true;
}

static std::atomic<int> g_subsurface_rays{-1};
void SetSubsurfaceRays(int shift) {
  g_subsurface_rays.store(std::clamp(shift, -1, 3), std::memory_order_relaxed);
}
int SubsurfaceRaysSet() {
  return g_subsurface_rays.load(std::memory_order_relaxed);
}
uint32_t SubsurfaceRaysShift(uint32_t since_cut, uint32_t quality, uint32_t test_bits) {
  if (const int set = SubsurfaceRaysSet(); set >= 0) return static_cast<uint32_t>(set);
  if ((test_bits & 512u) != 0) return 0;
  const uint32_t always = quality >= 1 ? 1u : 0u;
  if ((test_bits & 1024u) != 0) return always;
  return always + (since_cut == 0 ? 2u : since_cut == 1 ? 1u : 0u);
}
uint32_t SubsurfaceLampRaysShift(uint32_t since_cut, bool pair, uint32_t test_bits) {
  const uint32_t shift = SubsurfaceRaysShift(since_cut, pair ? 1u : 0u, test_bits);
  return SubsurfaceRaysSet() >= 0 || (test_bits & 512u) != 0 ? shift : std::max(shift, pair ? 1u : 2u);
}
uint32_t SubsurfaceAoRaysShift(uint32_t since_cut, uint32_t test_bits) {
  if (const int set = SubsurfaceRaysSet(); set >= 0) return static_cast<uint32_t>(set);
  if ((test_bits & 512u) != 0) return 0;
  return since_cut == 0 && (test_bits & 1024u) == 0 ? 3u : 2u;
}

// The environment's rays a pixel (path_indirect.hlsl, PathIndirectBase; docs/plan.md, "Steady noise"): one at the
// low and medium qualities, four at the high (the release's), eight at the ultra; or the tests' (SetPathRays).
uint32_t PathRays(uint32_t quality) {
  if (g_path_rays != 0) return std::min(g_path_rays, 8u);
  return quality <= 1 ? 1u : quality == 2 ? 4u : 8u;
}

bool RecordPathIndirect(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, uint32_t /*hits*/,
                        D3D12_GPU_VIRTUAL_ADDRESS reflect_buffer, bool contact, bool emissive, uint32_t emissive_k,
                        bool sky_to_composite, uint32_t quality, uint32_t test_bits, uint32_t since_cut,
                        IndirectMode mode, void (*before_extra)(void*), void* context) {
  if (!ready() || in.fit == 0 || g_constants_last == 0 || in.width == 0 || in.height == 0 || reflect_buffer == 0)
    return false;
  const uint64_t pixels = uint64_t{in.width} * in.height;
  // Two non-overlapping worklists in g_lists: [0..pixels) = all glossy/metal specular (env + char);
  // [pixels..2*pixels) = character diffuse (100% disjoint writes, zero collision even at 100% overlap); then the glow
  // pass's starts (2 words a pixel: pixel_lists.hlsli's GlowStartAt).
  if (pixels > UINT32_MAX / 16 || !MakeLists(list, pixels * 4)) return false;
  gi::LightInputs p = in;
  const uint32_t ek = emissive_k >= 63u ? 31u : std::min(emissive_k, 30u);
  // Bits 1-3 are the scenery's ray count less one. RT and PT have different diffuse budgets.
  const uint32_t rays = mode == IndirectMode::kPath ? PathRays(quality) : (quality >= 2u ? 2u : 1u);
  // One ray for two pixels of a surface in RT Performance, but for the frames in which Ray Reconstruction has no
  // history and the tests' pictures. Bit 15: on the even squares alone, each of the two passes its own.
  const uint32_t pairs =
      mode != IndirectMode::kPath && quality < 2u && since_cut >= 2 && (test_bits >> 24) == 0 ? g_scenery_pairs : 0u;
  const bool squares = pairs == 2;
  p.rays = 1u | ((rays - 1u) << 1) | ((quality & 3u) << 4) | (static_cast<uint32_t>(mode) << 6) | (ek << 8) |
           (sky_to_composite ? 0x2000u : 0u) | (emissive ? 0x4000u : 0u) | (squares ? 0x8000u : 0u);
  // The low 16: the add-on's g_pt_debug; bits 16-17: the subsurface pixels' rays (PathIndirectChar); bits 18-25:
  // g_pt_debug's bits 16-23. Bit 26 is contact. Bit 27 requests
  // extra character samples while RR rebuilds its history. Bits 28-31: g_pt_debug's bits 24-27.
  const bool warming = since_cut < 2 && !(test_bits & (512u | 1024u));
  p.samples_pitch = (contact ? 0x4000000u : 0u) | (warming ? 0x8000000u : 0u) |
                    (SubsurfaceRaysShift(since_cut, quality, test_bits) << 16) | (test_bits & 0xFFFFu) |
                    (((test_bits >> 16) & 0xFFu) << 18) | (((test_bits >> 24) & 15u) << 28);
  Bind(list, p, g_constants_last, reflect_buffer, g_lists->GetGPUVirtualAddress());
  list->SetPipelineState(g_pixel_begin);
  list->Dispatch(1, 1, 1);
  compute::UavBarrier(list);
  if (pairs == 0 || squares) {
    list->SetPipelineState(g_path_base);
    list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  }
  if (pairs != 0) {
    list->SetPipelineState(g_path_pairs);
    list->Dispatch(((in.width + 1) / 2 + 7) / 8, (in.height + 7) / 8, 1);
  }
  compute::UavBarrier(list);
  if (before_extra) before_extra(context);
  // Environment specular and character pixels are 100% disjoint: overlap both tail passes without an inter-pass
  // barrier.
  const uint32_t groups = static_cast<uint32_t>((pixels + 63) / 64);
  const uint32_t gx = std::min(groups, kPixelExtraGroupsWide);
  const uint32_t gy = (groups + kPixelExtraGroupsWide - 1) / kPixelExtraGroupsWide;
  list->SetPipelineState(g_path_spec);
  list->Dispatch(gx, gy, 1);
  list->SetPipelineState(g_path_char);
  list->Dispatch(gx, gy, 1);
  // (The base pass left the starts: none where the constants give neither.)
  if (g_glow_count_last != 0 || (g_constants_kept.probe_flags & kLampsLifted) != 0) {
    list->SetPipelineState(g_path_glow);
    list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  }
  compute::UavBarrier(list);
  // The light where their rays met what moves, for the next frame's.
  if ((g_bounce_flags & 1u) != 0 && (g_bounce_test & 1024u) == 0) {
    list->SetPipelineState(g_moving_update);
    list->Dispatch((kMovingSlots + 63) / 64, 1, 1);  // threads past the list's count return at once
    compute::UavBarrier(list);
  }
  return true;
}

uint64_t GlowSeenAt() {
  return kGlowSeenOffset;
}

#ifdef FF7RT_TEST_SHADERS
ID3D12PipelineState** PassPipeline(const std::string& symbol) {
  const std::pair<const char*, ID3D12PipelineState**> passes[] = {
      {"PathIndirectBase", &g_path_base}, {"PathIndirectPairs", &g_path_pairs}, {"PathIndirectSpec", &g_path_spec},
      {"PathIndirectChar", &g_path_char}, {"PathGlow", &g_path_glow},           {"MovingUpdate", &g_moving_update},
      {"BounceList", &g_bounce_list},     {"BounceUpdate", &g_bounce_update},
  };
  for (const auto& [name, pipeline] : passes)
    if (symbol == name) return pipeline;
  return nullptr;
}
#endif

void UseLamps(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS lamps) {
  g_lamps_last = lamps != 0 ? CopiedLamps(list, lamps) : 0;
}

ID3D12Resource* ListBuffer() {
  std::lock_guard lock(g_lists_mutex);
  return g_lists;
}

void Tick() {
  std::lock_guard lock(g_lists_mutex);
  ++g_lists_tick;
  if (!g_lists_old.empty()) DrainRetiredListsLocked();
}

ID3D12RootSignature* RootSignature() {
  return g_root;
}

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
