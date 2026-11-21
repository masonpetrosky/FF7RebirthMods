// SPDX-License-Identifier: MIT

#include "gi.hpp"

#include <atomic>
#include <cstring>
#include <vector>

#include "compute.hpp"
#include "kGiCalibrate.h"
#include "kGiLevel.h"
#include "kGiLight.h"
#include "kGiMarker.h"

namespace ff7rt::gi {
namespace {

ID3D12RootSignature* g_root = nullptr;  // the marker's
ID3D12PipelineState* g_marker = nullptr;
ID3D12RootSignature* g_light_root = nullptr;
ID3D12PipelineState* g_light = nullptr;
ID3D12PipelineState* g_calibrate = nullptr;
ID3D12RootSignature* g_level_root = nullptr;
ID3D12PipelineState* g_level = nullptr;
ID3D12Resource* g_histogram = nullptr;
ID3D12Resource* g_level_buffer = nullptr;
// The sky for the log: a readback ring of kLevelBytes slots, mapped for good, and the blocks recorded so far.
constexpr uint32_t kReadbackSlots = 8;
ID3D12Resource* g_sky_readback = nullptr;
const uint8_t* g_sky_mapped = nullptr;
std::atomic<uint64_t> g_blocks{0};

// The game's descriptors, written into its own heap for each dispatch: volatile.
constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
constexpr uint32_t kCalibrationStep = 16;  // sky_level.hlsli's
constexpr uint32_t kLevelConstants = 5;    // gi.hlsl's LevelConstants

uint32_t Bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  // The marker: one table, B's UAV (the game's descriptor).
  static const D3D12_DESCRIPTOR_RANGE1 b = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kVolatile, 0};
  g_root = compute::MakeRootSignature(device, {compute::RootTable(&b)}, "the ambient light's", error);
  if (g_root == nullptr) return false;
  g_marker = compute::MakePipeline(device, g_root, kGiMarker, sizeof(kGiMarker), "the ambient light's marker", error);
  if (g_marker == nullptr) return false;
  // Our first light and Calibrate: the game's depth, G-buffers A and B and B (a table each), our buffers as root views,
  // the View, the constants, the tests' Out and the votes.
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
  g_light_root = compute::MakeRootSignature(device, params, "our first light's", error);
  if (g_light_root == nullptr) return false;
  g_light = compute::MakePipeline(device, g_light_root, kGiLight, sizeof(kGiLight), "our first light", error);
  g_calibrate = g_light == nullptr ? nullptr
                                   : compute::MakePipeline(device, g_light_root, kGiCalibrate, sizeof(kGiCalibrate),
                                                           "the sky's calibration", error);
  if (g_calibrate == nullptr) return false;
  // The sky's level: the votes and the sky (root UAVs), its settings.
  g_level_root = compute::MakeRootSignature(device,
                                            {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0),
                                             compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1),
                                             compute::RootConstants(0, 0, kLevelConstants)},
                                            "the sky level's", error);
  if (g_level_root == nullptr) return false;
  g_level = compute::MakePipeline(device, g_level_root, kGiLevel, sizeof(kGiLevel), "the sky's level", error);
  if (g_level == nullptr) return false;
  // Our buffers (zeroed: no sky until Level's first run gives it).
  const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  g_histogram = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kLevelBins} * 3 * 4, uav,
                                    D3D12_RESOURCE_STATE_COMMON);
  g_level_buffer = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kLevelBytes, uav, D3D12_RESOURCE_STATE_COMMON);
  g_sky_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, kLevelBytes * kReadbackSlots,
                                       D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  void* mapped = nullptr;
  if (g_histogram == nullptr || g_level_buffer == nullptr || g_sky_readback == nullptr ||
      FAILED(g_sky_readback->Map(0, nullptr, &mapped)) || mapped == nullptr) {
    *error = "the ambient light's buffers were not made";
    return false;
  }
  g_sky_mapped = static_cast<const uint8_t*>(mapped);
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
  for (IUnknown* p :
       {static_cast<IUnknown*>(g_marker), static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_light),
        static_cast<IUnknown*>(g_calibrate), static_cast<IUnknown*>(g_light_root), static_cast<IUnknown*>(g_level),
        static_cast<IUnknown*>(g_level_root), static_cast<IUnknown*>(g_histogram),
        static_cast<IUnknown*>(g_level_buffer), static_cast<IUnknown*>(g_sky_readback)})
    compute::Release(p);
  g_marker = g_light = g_calibrate = g_level = nullptr;
  g_root = g_light_root = g_level_root = nullptr;
  g_histogram = g_level_buffer = g_sky_readback = nullptr;
}

bool ready() { return g_marker != nullptr && g_light != nullptr && g_level != nullptr; }

ID3D12Resource* HistogramBuffer() { return g_histogram; }
ID3D12Resource* LevelBuffer() { return g_level_buffer; }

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
}

ID3D12RootSignature* LightRoot() { return g_light_root; }

void BindLight(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  list->SetComputeRootSignature(g_light_root);
  list->SetComputeRootDescriptorTable(kParamDepth, in.depth);
  list->SetComputeRootDescriptorTable(kParamGBufferA, in.gbuffer_a);
  list->SetComputeRootDescriptorTable(kParamGBufferB, in.gbuffer_b);
  if (in.b.ptr != 0) list->SetComputeRootDescriptorTable(kParamB, in.b);
  const D3D12_GPU_VIRTUAL_ADDRESS views[9] = {in.tlas,         in.records,        in.uv_soup, in.masks, in.albedo_records,
                                              in.albedo_tiles, in.section_albedo, in.soup,    in.sky_level};
  for (UINT i = 0; i < 9; ++i) list->SetComputeRootShaderResourceView(kParamTlas + i, views[i]);
  list->SetComputeRootConstantBufferView(kParamView, in.view);
  uint32_t constants[kLightConstants];
  PackLightConstants(in, constants);
  list->SetComputeRoot32BitConstants(kParamConstants, kLightConstants, constants, 0);
  if (in.histogram != 0) list->SetComputeRootUnorderedAccessView(kParamHistogram, in.histogram);
}

void RecordCalibrate(ID3D12GraphicsCommandList* list, const LightInputs& in) {
  if (g_calibrate == nullptr || in.width == 0 || in.height == 0 || in.histogram == 0) return;
  BindLight(list, in);
  list->SetPipelineState(g_calibrate);
  const uint32_t grid_x = (in.width + kCalibrationStep - 1) / kCalibrationStep;
  const uint32_t grid_y = (in.height + kCalibrationStep - 1) / kCalibrationStep;
  list->Dispatch((grid_x + 7) / 8, (grid_y + 7) / 8, 1);
}

void RecordLevel(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS histogram, D3D12_GPU_VIRTUAL_ADDRESS level,
                 const LevelSettings& settings) {
  if (g_level == nullptr) return;
  list->SetComputeRootSignature(g_level_root);
  list->SetComputeRootUnorderedAccessView(0, histogram);
  list->SetComputeRootUnorderedAccessView(1, level);
  const uint32_t constants[kLevelConstants] = {Bits(settings.first_sky[0]), Bits(settings.first_sky[1]),
                                               Bits(settings.first_sky[2]), Bits(settings.blend), settings.min_votes};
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

void RecordAtSampleGi(ID3D12GraphicsCommandList* list, LightInputs in, const LevelSettings& settings) {
  if (!ready() || g_histogram == nullptr || g_level_buffer == nullptr) return;
  in.sky_level = g_level_buffer->GetGPUVirtualAddress();
  in.histogram = g_histogram->GetGPUVirtualAddress();
  // From COMMON (where our blocks leave them, and buffers decay to): the votes and the sky written, then the sky read
  // by our light; back to COMMON for the next list that uses them.
  compute::Transition(list, g_histogram, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  RecordCalibrate(list, in);
  compute::UavBarrier(list);
  RecordLevel(list, in.histogram, in.sky_level, settings);
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  RecordLight(list, in);
  compute::Transition(list, g_histogram, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  // The sky into the log's readback ring.
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                      D3D12_RESOURCE_STATE_COPY_SOURCE);
  const uint64_t block = g_blocks.fetch_add(1);
  list->CopyBufferRegion(g_sky_readback, (block % kReadbackSlots) * kLevelBytes, g_level_buffer, 0, kLevelBytes);
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
}

bool ReadSky(float rgb[3], uint32_t* updates) {
  const uint64_t blocks = g_blocks.load();
  if (g_sky_mapped == nullptr || blocks < kReadbackSlots) return false;
  const uint8_t* slot = g_sky_mapped + (blocks % kReadbackSlots) * kLevelBytes;  // the oldest
  memcpy(rgb, slot, 12);
  memcpy(updates, slot + 12, 4);
  return true;
}

}  // namespace ff7rt::gi
