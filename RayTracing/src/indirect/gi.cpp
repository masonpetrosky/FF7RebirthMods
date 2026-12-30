// SPDX-License-Identifier: MIT

#include "indirect/gi.hpp"

#include <cmath>
#include <cstring>

#include "atmosphere/mist.hpp"
#include "gpu/compute.hpp"
#include "kGiLevel.h"
#ifdef FF7RT_TEST_SHADERS
#include "kGiMarker.h"
#endif
#include "direct/sun_map.h"

namespace ff7rt::gi {
namespace {

ID3D12RootSignature* g_root = nullptr;  // the marker's
ID3D12PipelineState* g_marker = nullptr;
ID3D12RootSignature* g_level_root = nullptr;
ID3D12PipelineState* g_level = nullptr;
ID3D12Resource* g_level_buffer = nullptr;
// The game's descriptors, written into its own heap for each dispatch: volatile.
constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
constexpr uint32_t kLevelConstants = 7;  // gi.hlsl's LevelConstants

uint32_t Bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
#ifdef FF7RT_TEST_SHADERS
  // The marker (tests only): one table, B's UAV (the game's descriptor).
  static const D3D12_DESCRIPTOR_RANGE1 b = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kVolatile, 0};
  g_root = compute::MakeRootSignature(device, {compute::RootTable(&b)}, "the ambient light's", error);
  if (g_root == nullptr) return false;
  g_marker = compute::MakePipeline(device, g_root, kGiMarker, sizeof(kGiMarker), "the ambient light's marker", error);
  if (g_marker == nullptr) return false;
#endif
  // The words our passes share (a root UAV), their values.
  g_level_root = compute::MakeRootSignature(
      device, {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), compute::RootConstants(0, 0, kLevelConstants)},
      "the sky level's", error);
  if (g_level_root == nullptr) return false;
  g_level = compute::MakePipeline(device, g_level_root, kGiLevel, sizeof(kGiLevel), "the sky's level", error);
  if (g_level == nullptr) return false;
  // Our buffer (zeroed: no light of ours until Level's first run).
  const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  static_assert(sun_map::kSunMapAt >= kLevelBytes, "the level's shadow map lies behind the sky's words");
  g_level_buffer =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, mist::kMistEnd, uav, D3D12_RESOURCE_STATE_COMMON);
  if (g_level_buffer == nullptr) {
    *error = "the ambient light's buffers were not made";
    return false;
  }
  g_level_buffer->SetName(L"FF7RT sky");
  return true;
}

void Shutdown() {
  for (IUnknown* p : {static_cast<IUnknown*>(g_marker), static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_level),
                      static_cast<IUnknown*>(g_level_root), static_cast<IUnknown*>(g_level_buffer)})
    compute::Release(p);
  g_marker = g_level = nullptr;
  g_root = g_level_root = nullptr;
  g_level_buffer = nullptr;
}

bool ready() {
  return g_level != nullptr;
}

ID3D12Resource* LevelBuffer() {
  return g_level_buffer;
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

void RecordLevel(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS level, const LevelSettings& settings) {
  if (g_level == nullptr) return;
  list->SetComputeRootSignature(g_level_root);
  list->SetComputeRootUnorderedAccessView(0, level);
  const uint32_t constants[kLevelConstants] = {Bits(settings.sky[0]),         Bits(settings.sky[1]),
                                               Bits(settings.sky[2]),         settings.mist ? 1u : 0u,
                                               Bits(settings.spread.lean[0]), Bits(settings.spread.lean[1]),
                                               Bits(settings.spread.ground)};
  list->SetComputeRoot32BitConstants(1, kLevelConstants, constants, 0);
  list->SetPipelineState(g_level);
  list->Dispatch(1, 1, 1);
}

void RecordSky(ID3D12GraphicsCommandList* list, LightInputs& in, const LevelSettings& settings,
               const mist::Inputs* fog) {
  in.sky_level = g_level_buffer->GetGPUVirtualAddress();
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  RecordLevel(list, in.sky_level, settings);
  if (fog != nullptr) {
    mist::Inputs fill = *fog;
    fill.view = in.view;
    fill.grid = in.sky_level;
    mist::Record(list, fill);  // (the level writes other words: no barrier between the two)
  }
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void RecordEnd(ID3D12GraphicsCommandList* list) {
  compute::Transition(list, g_level_buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                      D3D12_RESOURCE_STATE_COMMON);
}

}  // namespace ff7rt::gi
