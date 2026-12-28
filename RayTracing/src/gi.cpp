// SPDX-License-Identifier: MIT

#include "gi.hpp"

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "bake_grid.hpp"
#include "compute.hpp"
#include "kGiCalibrate.h"
#include "kGiLevel.h"
#include "mist.hpp"
#ifdef FF7RT_TEST_SHADERS
#include "kGiLight.h"
#include "kGiMarker.h"
#include "kGiReuse.h"
#include "kGiTrace.h"
#endif
#include "sun_map.h"

namespace ff7rt::gi {
namespace {

ID3D12Device* g_device = nullptr;       // Initialize's (not held: Shutdown comes with the device's end)
ID3D12RootSignature* g_root = nullptr;  // the marker's
ID3D12PipelineState* g_marker = nullptr;
ID3D12RootSignature* g_light_root = nullptr;
ID3D12PipelineState* g_light = nullptr;
ID3D12PipelineState* g_calibrate = nullptr;
ID3D12PipelineState* g_trace = nullptr;
ID3D12PipelineState* g_reuse = nullptr;
ID3D12RootSignature* g_level_root = nullptr;
ID3D12PipelineState* g_level = nullptr;
ID3D12Resource* g_histogram = nullptr;
ID3D12Resource* g_level_buffer = nullptr;
// The sky for the log: a readback ring of kReadBytes slots, mapped for good, and the blocks recorded so far.
constexpr uint32_t kReadbackSlots = 8;
constexpr uint64_t kReadBytes = bake_grid::kGridCellsAt;  // the level's words and what lies before the grid's cells
ID3D12Resource* g_sky_readback = nullptr;
const uint8_t* g_sky_mapped = nullptr;
std::atomic<uint64_t> g_blocks{0};
// A carried-over sky (SeedSky): its bytes as the sky's buffer holds them, in an upload buffer mapped for good, written
// into the sky's buffer by the next RecordSky.
ID3D12Resource* g_seed = nullptr;
uint8_t* g_seed_mapped = nullptr;
std::atomic<bool> g_seed_pending{false};
// The reuse's records (SamplesBuffer): the one in use and its size, and smaller ones a list in flight may still use.
std::mutex g_samples_mutex;
ID3D12Resource* g_samples = nullptr;
uint64_t g_samples_bytes = 0;
std::vector<ID3D12Resource*> g_retired_samples;

// The game's descriptors, written into its own heap for each dispatch: volatile.
constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
constexpr uint32_t kCalibrationStep = 16;  // sky_level.hlsli's
constexpr uint32_t kLevelConstants = 20;   // gi.hlsl's LevelConstants

uint32_t Bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  g_device = device;
#ifdef FF7RT_TEST_SHADERS
  // The marker (tests only): one table, B's UAV (the game's descriptor).
  static const D3D12_DESCRIPTOR_RANGE1 b = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kVolatile, 0};
  g_root = compute::MakeRootSignature(device, {compute::RootTable(&b)}, "the ambient light's", error);
  if (g_root == nullptr) return false;
  g_marker = compute::MakePipeline(device, g_root, kGiMarker, sizeof(kGiMarker), "the ambient light's marker", error);
  if (g_marker == nullptr) return false;
#endif
  // Sky calibration (and tests' first light, Trace and Reuse): the game's depth, G-buffers A and B and B (a table
  // each), our buffers as root views, the View, the constants, the tests' Out, the votes and the reuse's records.
  static const D3D12_DESCRIPTOR_RANGE1 ranges[4] = {
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, kVolatile, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, kVolatile, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, kVolatile, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kVolatile, 0},
  };
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (const D3D12_DESCRIPTOR_RANGE1& r : ranges) params.push_back(compute::RootTable(&r));
  for (UINT t = 3; t <= 11; ++t) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(0, 99, kLightConstants));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 4));
  g_light_root = compute::MakeRootSignature(device, params, "our first light's", error);
  if (g_light_root == nullptr) return false;
  g_calibrate =
      compute::MakePipeline(device, g_light_root, kGiCalibrate, sizeof(kGiCalibrate), "the sky's calibration", error);
  if (g_calibrate == nullptr) return false;
#ifdef FF7RT_TEST_SHADERS
  g_light = compute::MakePipeline(device, g_light_root, kGiLight, sizeof(kGiLight), "our first light", error);
  if (g_light == nullptr) return false;
  g_trace = compute::MakePipeline(device, g_light_root, kGiTrace, sizeof(kGiTrace), "our first light's rays", error);
  if (g_trace == nullptr) return false;
  g_reuse = compute::MakePipeline(device, g_light_root, kGiReuse, sizeof(kGiReuse), "our first light's reuse", error);
  if (g_reuse == nullptr) return false;
#endif
  // The sky's level: the votes and the sky (root UAVs), its settings.
  g_level_root = compute::MakeRootSignature(
      device,
      {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1),
       compute::RootConstants(0, 0, kLevelConstants)},
      "the sky level's", error);
  if (g_level_root == nullptr) return false;
  g_level = compute::MakePipeline(device, g_level_root, kGiLevel, sizeof(kGiLevel), "the sky's level", error);
  if (g_level == nullptr) return false;
  // Our buffers (zeroed: no sky until Level's first run gives it).
  const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  g_histogram = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT,
                                    uint64_t{kHistogramWords} * 4 + uint64_t{kVotesAcross} * kVotesDown * kVoteBytes,
                                    uav, D3D12_RESOURCE_STATE_COMMON);
  static_assert(bake_grid::kGridHeaderAt >= kLevelBytes, "the bake's grid lies behind the sky level's words");
  g_level_buffer =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, mist::kMistEnd, uav, D3D12_RESOURCE_STATE_COMMON);
  g_sky_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, kReadBytes * kReadbackSlots,
                                       D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  g_seed = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, kLevelBytes, D3D12_RESOURCE_FLAG_NONE,
                               D3D12_RESOURCE_STATE_GENERIC_READ);
  void* mapped = nullptr;
  void* seed_mapped = nullptr;
  if (g_histogram == nullptr || g_level_buffer == nullptr || g_sky_readback == nullptr || g_seed == nullptr ||
      FAILED(g_sky_readback->Map(0, nullptr, &mapped)) || mapped == nullptr ||
      FAILED(g_seed->Map(0, nullptr, &seed_mapped)) || seed_mapped == nullptr) {
    *error = "the ambient light's buffers were not made";
    return false;
  }
  g_sky_mapped = static_cast<const uint8_t*>(mapped);
  g_seed_mapped = static_cast<uint8_t*>(seed_mapped);
  g_seed_pending = false;
  g_blocks = 0;
  g_histogram->SetName(L"FF7RT sky votes");
  g_level_buffer->SetName(L"FF7RT sky");
  g_sky_readback->SetName(L"FF7RT sky readback");
  return true;
}

void Shutdown() {
  if (g_sky_readback != nullptr && g_sky_mapped != nullptr) {
    const D3D12_RANGE none = {0, 0};
    g_sky_readback->Unmap(0, &none);
  }
  g_sky_mapped = nullptr;
  if (g_seed != nullptr && g_seed_mapped != nullptr) g_seed->Unmap(0, nullptr);
  g_seed_mapped = nullptr;
  g_seed_pending = false;
  for (IUnknown* p :
       {static_cast<IUnknown*>(g_marker), static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_light),
        static_cast<IUnknown*>(g_calibrate), static_cast<IUnknown*>(g_trace), static_cast<IUnknown*>(g_reuse),
        static_cast<IUnknown*>(g_light_root), static_cast<IUnknown*>(g_level), static_cast<IUnknown*>(g_level_root),
        static_cast<IUnknown*>(g_histogram), static_cast<IUnknown*>(g_level_buffer),
        static_cast<IUnknown*>(g_sky_readback), static_cast<IUnknown*>(g_seed)})
    compute::Release(p);
  g_marker = g_light = g_calibrate = g_trace = g_reuse = g_level = nullptr;
  g_root = g_light_root = g_level_root = nullptr;
  g_histogram = g_level_buffer = g_sky_readback = g_seed = nullptr;
  {
    std::lock_guard lock(g_samples_mutex);
    compute::Release(g_samples);
    for (ID3D12Resource* r : g_retired_samples) compute::Release(r);
    g_samples = nullptr;
    g_samples_bytes = 0;
    g_retired_samples.clear();
  }
  g_device = nullptr;
}

bool ready() {
#ifdef FF7RT_TEST_SHADERS
  return g_marker != nullptr && g_light != nullptr && g_calibrate != nullptr && g_level != nullptr &&
         g_trace != nullptr && g_reuse != nullptr;
#else
  return g_calibrate != nullptr && g_level != nullptr;
#endif
}

ID3D12Resource* HistogramBuffer() {
  return g_histogram;
}
ID3D12Resource* LevelBuffer() {
  return g_level_buffer;
}

ID3D12Resource* SamplesBuffer(uint64_t bytes) {
  std::lock_guard lock(g_samples_mutex);
  if (g_samples != nullptr && g_samples_bytes >= bytes) return g_samples;
  if (g_device == nullptr || bytes == 0) return nullptr;
  ID3D12Resource* made = compute::MakeBuffer(g_device, D3D12_HEAP_TYPE_DEFAULT, bytes,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (made == nullptr) return nullptr;
  made->SetName(L"FF7RT ambient light samples");
  if (g_samples != nullptr) g_retired_samples.push_back(g_samples);
  g_samples = made;
  g_samples_bytes = bytes;
  return g_samples;
}

void Record(ID3D12GraphicsCommandList* list, Mode mode, D3D12_GPU_DESCRIPTOR_HANDLE b, uint32_t width,
            uint32_t height) {
  if (mode != Mode::kMarker || g_marker == nullptr || width == 0 || height == 0) return;
  list->SetComputeRootSignature(g_root);
  list->SetComputeRootDescriptorTable(0, b);
  list->SetPipelineState(g_marker);
  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);  // gi.hlsl's [numthreads(8, 8, 1)]
}

void PackLightConstants(const LightInputs& in, uint32_t c[kLightConstants]) {
  c[0] = Bits(in.normal_bias);
  c[1] = Bits(in.normal_scale);
  c[2] = (in.rays & 0xFFFFu) | (in.frame << 16);
  c[3] = in.out_pitch;
  c[4] = in.alpha_limits[0];
  c[5] = in.alpha_limits[1];
  c[6] = in.alpha_limits[2];
  c[7] = in.albedo_tile_count;
  c[8] = in.section_slots;
  c[9] = in.environment_instances;
  c[10] = in.soup_triangles;
  c[11] = Bits(in.pre_exposure);
  for (int i = 0; i < 3; ++i) c[12 + i] = Bits(in.sun_color[i]);
  c[15] = Bits(in.sky_on ? 1.0f : 0.0f);
  for (int i = 0; i < 3; ++i) c[16 + i] = Bits(in.to_sun[i]);
  c[19] = Bits(in.max_distance);
  c[20] = in.samples_pitch;
}

ID3D12RootSignature* LightRoot() {
  return g_light_root;
}

void BindLight(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  list->SetComputeRootSignature(g_light_root);
  list->SetComputeRootDescriptorTable(kParamDepth, in.depth);
  list->SetComputeRootDescriptorTable(kParamGBufferA, in.gbuffer_a);
  list->SetComputeRootDescriptorTable(kParamGBufferB, in.gbuffer_b);
  if (in.b.ptr != 0) list->SetComputeRootDescriptorTable(kParamB, in.b);
  const D3D12_GPU_VIRTUAL_ADDRESS views[9] = {in.tlas,           in.records,        in.uv_soup,
                                              in.masks,          in.albedo_records, in.albedo_tiles,
                                              in.section_albedo, in.soup,           in.sky_level};
  for (UINT i = 0; i < 9; ++i) list->SetComputeRootShaderResourceView(kParamTlas + i, views[i]);
  list->SetComputeRootConstantBufferView(kParamView, in.view);
  uint32_t constants[kLightConstants];
  PackLightConstants(in, constants);
  list->SetComputeRoot32BitConstants(kParamConstants, kLightConstants, constants, 0);
  if (in.histogram != 0) list->SetComputeRootUnorderedAccessView(kParamHistogram, in.histogram);
  if (in.fit != 0) list->SetComputeRootUnorderedAccessView(kParamFit, in.fit);
}

namespace {
// The surfaces that the calibration looks at in a frame: every kCalibrationStep-th pixel each way, and of those rows
// every kCalibrateEvery-th.
struct Looked {
  uint32_t across, down;
  bool HasRecords() const { return across <= kVotesAcross && down <= kVotesDown; }
};
Looked LookedAt(uint32_t width, uint32_t height) {
  const uint32_t rows = (height + kCalibrationStep - 1) / kCalibrationStep;
  return {(width + kCalibrationStep - 1) / kCalibrationStep, (rows + kCalibrateEvery - 1) / kCalibrateEvery};
}
}  // namespace

void RecordCalibrate(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  if (g_calibrate == nullptr || in.width == 0 || in.height == 0 || in.histogram == 0 || in.fit == 0) return;
  BindLight(list, in);
  list->SetPipelineState(g_calibrate);
  const Looked at = LookedAt(in.width, in.height);
  list->Dispatch(at.across, at.down, 1);  // a thread group each (its 64 rays)
}

void RecordLevel(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS histogram, D3D12_GPU_VIRTUAL_ADDRESS level,
                 const LevelSettings& settings, float dt, float sun_lux) {
  if (g_level == nullptr) return;
  list->SetComputeRootSignature(g_level_root);
  list->SetComputeRootUnorderedAccessView(0, histogram);
  list->SetComputeRootUnorderedAccessView(1, level);
  const uint32_t constants[kLevelConstants] = {Bits(settings.first_sky[0]),
                                               Bits(settings.first_sky[1]),
                                               Bits(settings.first_sky[2]),
                                               Bits(settings.time_constant),
                                               settings.min_votes,
                                               Bits(dt),
                                               settings.room_bake ? 1u : 0u,
                                               Bits(sun_lux),
                                               Bits(settings.day_cap),
                                               Bits(std::log2(settings.day_shut)),
                                               Bits(std::log2(settings.day_open)),
                                               Bits(settings.day_raise),
                                               Bits(settings.day_up_to),
                                               settings.forget ? 1u : 0u,
                                               Bits(settings.sun_taken),
                                               Bits(settings.sun_region),
                                               Bits(settings.fill),
                                               Bits(settings.fill_dim),
                                               settings.arriving ? 1u : 0u,
                                               settings.mist ? 1u : 0u};
  list->SetComputeRoot32BitConstants(2, kLevelConstants, constants, 0);
  list->SetPipelineState(g_level);
  list->Dispatch(1, 1, 1);
}

void RecordLight(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  if (g_light == nullptr || in.width == 0 || in.height == 0) return;
  BindLight(list, in);
  list->SetPipelineState(g_light);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
}

void RecordTrace(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  if (g_trace == nullptr || in.width == 0 || in.height == 0 || in.samples == 0) return;
  BindLight(list, in);
  list->SetComputeRootUnorderedAccessView(kParamSamples, in.samples);
  list->SetPipelineState(g_trace);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
}

void RecordReuse(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  if (g_reuse == nullptr || in.width == 0 || in.height == 0 || in.samples == 0) return;
  BindLight(list, in);
  list->SetComputeRootUnorderedAccessView(kParamSamples, in.samples);
  list->SetPipelineState(g_reuse);
  list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
}

void LevelSettings::ByTheGrid() {
  day_shut = bake_grid::kDayShut;
  day_open = 10 * day_shut;
  day_cap = bake_grid::kDayMore;
  day_raise = bake_grid::kDayRaise;
  day_up_to = bake_grid::kDayUpTo;
}

void SeedSky(const float rgb[3]) {
  if (g_seed_mapped == nullptr) return;
  uint32_t words[kLevelBytes / 4] = {};
  memcpy(words, rgb, 12);
  words[3] = 1;  // an update count of 1: the sky is taken as fitted (the probes light), and the votes move it capped
  memcpy(g_seed_mapped, words, sizeof(words));
  g_seed_pending = true;
}

void RecordSky(ID3D12GraphicsCommandList* list, LightInputs& in, const LevelSettings& settings,
               const bake_grid::Inputs* grid, const mist::Inputs* fog) {
  in.sky_level = g_level_buffer->GetGPUVirtualAddress();
  in.histogram = g_histogram->GetGPUVirtualAddress();
  // From COMMON (where our blocks leave them, and buffers decay to): the votes and the sky written, then the sky read
  // by our light. A carried-over sky first (SeedSky), once.
  compute::Transition(list, g_histogram, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (g_seed_pending.exchange(false)) {
    compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(g_level_buffer, 0, g_seed, 0, kLevelBytes);
    compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  } else {
    compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  // Calibrate uses only the high half for its frame index. Signal the room histogram and the votes that wait in its
  // otherwise unused ray count, without changing the subsequent passes.
  auto calibration = in;
  const bool wait = settings.votes_at_composite && LookedAt(in.width, in.height).HasRecords();
  calibration.rays = (settings.room_bake ? 0x8000u : 0u) | (wait ? 0x4000u : 0u);
  RecordCalibrate(list, calibration);
  compute::UavBarrier(list);
  const float lux = in.sun_color[0] * 0.2126f + in.sun_color[1] * 0.7152f + in.sun_color[2] * 0.0722f;
  RecordLevel(list, in.histogram, in.sky_level, settings, in.dt, lux);
  if (grid != nullptr) {
    bake_grid::Inputs fill = *grid;
    fill.view = in.view;
    fill.grid = in.sky_level;
    bake_grid::Record(list, fill);  // (the level writes the header alone: no barrier between the two)
  }
  if (fog != nullptr) {
    mist::Inputs fill = *fog;
    fill.view = in.view;
    fill.grid = in.sky_level;
    mist::Record(list, fill);
  }
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void RecordVotes(ID3D12GraphicsCommandList* list, bake_grid::VoteInputs in, uint32_t width, uint32_t height) {
  const Looked at = LookedAt(width, height);
  if (g_histogram == nullptr || !at.HasRecords()) return;
  in.across = at.across;
  in.down = at.down;
  in.bakes.grid = g_histogram->GetGPUVirtualAddress();
  compute::Transition(list, g_histogram, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  bake_grid::RecordVotes(list, in);
  compute::Transition(list, g_histogram, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
}

bool RecordRays(ID3D12GraphicsCommandList* list, LightInputs& in, bool reuse) {
  if (!reuse) {
    RecordLight(list, in);
    return true;
  }
  ID3D12Resource* samples = SamplesBuffer(uint64_t{in.width} * in.height * kSampleBytes);
  if (samples == nullptr) return false;
  in.samples = samples->GetGPUVirtualAddress();
  in.samples_resource = samples;
  in.samples_pitch = in.width;
  compute::Transition(list, samples, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  RecordTrace(list, in);
  compute::UavBarrier(list);
  return true;
}

void RecordEnd(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  compute::Transition(list, g_histogram, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (in.samples_resource != nullptr)
    compute::Transition(list, in.samples_resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  // The sky into the log's readback ring.
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                      D3D12_RESOURCE_STATE_COPY_SOURCE);
  const uint64_t block = g_blocks.fetch_add(1);
  list->CopyBufferRegion(g_sky_readback, (block % kReadbackSlots) * kReadBytes, g_level_buffer, 0, kReadBytes);
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
}

void RecordAtSampleGi(ID3D12GraphicsCommandList* list, LightInputs in, const LevelSettings& settings, bool reuse) {
  if (!ready() || g_histogram == nullptr || g_level_buffer == nullptr) return;
  RecordSky(list, in, settings);
  if (RecordRays(list, in, reuse) && reuse) RecordReuse(list, in);
  RecordEnd(list, in);
}

bool ReadSky(float rgb[3], uint32_t* updates, bool* room, float* guidance, float* ahead) {
  const uint64_t blocks = g_blocks.load();
  if (g_sky_mapped == nullptr || blocks < kReadbackSlots) return false;
  const uint8_t* slot = g_sky_mapped + (blocks % kReadbackSlots) * kReadBytes;  // the oldest
  memcpy(rgb, slot, 12);
  memcpy(updates, slot + 12, 4);
  if (room) *room = (*updates & kRoomLevel) != 0;
  if (guidance) memcpy(guidance, slot + 20, 16);
  if (ahead) memcpy(ahead, slot + bake_grid::kGridAheadAt, 4 * bake_grid::kGridAhead);
  *updates &= ~kRoomLevel;
  return true;
}

}  // namespace ff7rt::gi
