// SPDX-License-Identifier: MIT

#include "direct/direct_light.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>

#include "capture/native_leaf.hpp"
#include "common/gpu_markers.hpp"
#include "direct/direct_light_shared.h"
#include "gpu/compute.hpp"
#include "kDirectLightFinish.h"
#include "kDirectLightGuide.h"
#include "kDirectLightPT.h"
#ifdef FF7RT_TEST_SHADERS
#include "kDirectLightTest.h"
#endif
#include "geometry/scene_fit.hpp"
#include "lamps/lamps.hpp"

namespace ff7rt::direct_light {
namespace {

constexpr uint32_t kConstantSlots = 128;
constexpr uint32_t kRemapSlots = 64;
constexpr uint32_t kRemapWords = 2 * lamps::kMaxGiven;
constexpr uint32_t kMaxDimW = 7680, kMaxDimH = 4320;

struct ConstantsData {
  FF7RT_DIRECT_LIGHT_CONSTANTS_FIELDS
};
static_assert(sizeof(ConstantsData) == 192, "DirectLight constants layout matches direct_light.hlsl");
static_assert(offsetof(ConstantsData, sun_rows) == 80, "sun_rows must be 16-byte aligned for HLSL cbuffer packing");
static_assert(sizeof(ConstantsData) <= 256, "DirectLight constants fit in one 256-byte CBV slot");
static_assert(kFitPrevVerdictWord == scene_fit::kPrevVerdictAt,
              "DirectLightPT kFitPrevVerdictWord must match scene_fit::kPrevVerdictAt");

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_pt_pso = nullptr;
ID3D12PipelineState* g_test_pso = nullptr;
ID3D12PipelineState* g_finish_pso = nullptr;
ID3D12PipelineState* g_guide_pso = nullptr;
ID3D12Resource* g_state = nullptr;
ID3D12Resource* g_constants = nullptr;
uint8_t* g_constants_mapped = nullptr;

ID3D12Resource* g_remap = nullptr;
uint8_t* g_remap_mapped = nullptr;
std::atomic<uint32_t> g_remap_next{0};
std::mutex g_state_mutex;
uint64_t g_max_pixels = 0;
uint32_t g_plane_bytes = 0;
constexpr uint32_t kViews = 16;
static_assert(kViews < kRemapSlots && kViews <= kConstantSlots);
struct ViewSlot {
  ff7r::gpu::Markers markers;
  Microsoft::WRL::ComPtr<ID3D12Resource> state;
  bool reserved = false;
};
ViewSlot g_views[kViews];
void Collect() {
  for (auto& view : g_views) {
    view.markers.Poll();
    if (!view.reserved && !view.markers.progress.outstanding) view.state.Reset();
  }
}

ID3D12RootSignature* MakeRootSignature(ID3D12Device* device, std::string* error) {
  D3D12_DESCRIPTOR_RANGE ranges[10] = {};
  const UINT srv_regs[9] = {0, 1, 2, 7, 8, 9, 10, 11, 12};
  for (int i = 0; i < 9; ++i) {
    ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[i].NumDescriptors = 1;
    ranges[i].BaseShaderRegister = srv_regs[i];
  }
  ranges[9].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  ranges[9].NumDescriptors = 1;
  ranges[9].BaseShaderRegister = 3;

  D3D12_ROOT_PARAMETER params[26] = {};
  const auto cbv = [&](int idx, UINT reg, UINT space) {
    params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[idx].Descriptor = {reg, space};
  };
  const auto srv = [&](int idx, UINT reg) {
    params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[idx].Descriptor = {reg, 0};
  };
  const auto uav = [&](int idx, UINT reg) {
    params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[idx].Descriptor = {reg, 0};
  };
  cbv(0, 0, 99);
  cbv(1, 1, 0);
  srv(2, 3);
  srv(3, 4);
  srv(4, 5);
  srv(5, 6);
  srv(6, 14);
  srv(7, 15);
  uav(8, 0);
  uav(9, 1);
  uav(10, 2);
  for (int i = 0; i < 10; ++i) {
    params[11 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[11 + i].DescriptorTable = {1, &ranges[i]};
  }
  srv(21, 16);
  srv(22, 17);

  D3D12_ROOT_SIGNATURE_DESC desc = {};
  D3D12_DESCRIPTOR_RANGE leaf_ranges[2] = {};
  for (UINT i = 0; i < 2; i++) {
    leaf_ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i, 97, 0};
    params[23 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[23 + i].DescriptorTable = {1, leaf_ranges + i};
  }
  params[25].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[25].Constants = {0, 97, 2};
  desc.NumStaticSamplers = 1;
  desc.pStaticSamplers = &leaf::sampler;
  desc.NumParameters = 26;
  desc.pParameters = params;
  ID3DBlob* blob = nullptr;
  ID3DBlob* err_blob = nullptr;
  const HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err_blob);
  if (FAILED(hr) || blob == nullptr) {
    if (error != nullptr)
      *error = err_blob != nullptr
                   ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()), err_blob->GetBufferSize())
                   : "D3D12SerializeRootSignature failed";
    if (err_blob != nullptr) err_blob->Release();
    if (blob != nullptr) blob->Release();
    return nullptr;
  }
  if (err_blob != nullptr) err_blob->Release();
  ID3D12RootSignature* root = nullptr;
  const HRESULT made =
      device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
  blob->Release();
  if (FAILED(made)) {
    if (error != nullptr) *error = "CreateRootSignature failed";
    return nullptr;
  }
  return root;
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
  if (before == after) return;
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = res;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  list->ResourceBarrier(1, &b);
}

// A plane of four bytes a pixel, and all of the state (direct_light_shared.h): as many tiles as the pixels have in any
// shape.
uint32_t PlaneBytes(uint64_t pixels) {
  return static_cast<uint32_t>((pixels * 4u + 15u) & ~uint64_t{15});
}
uint64_t StateBytes(uint64_t pixels) {
  const uint64_t tiles = pixels / 64 + (kMaxDimW + kMaxDimH) / 8 + 1;
  return kStateView + uint64_t{PlaneBytes(pixels)} * kStatePlanes + tiles * kGuideTileBytes * 2u;
}

}  // namespace

bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error) {
  Shutdown();
  if (device == nullptr || max_width == 0 || max_height == 0 || max_width > kMaxDimW || max_height > kMaxDimH) {
    if (error != nullptr)
      *error = "invalid direct_light view size " + std::to_string(max_width) + " x " + std::to_string(max_height);
    return false;
  }
  g_root = MakeRootSignature(device, error);
  if (g_root == nullptr) return false;
  const compute::Pipeline pipelines[] = {
      {g_pt_pso, kDirectLightPT, "DirectLightPT"},
#ifdef FF7RT_TEST_SHADERS
      {g_test_pso, kDirectLightTest, "DirectLightTest"},
#endif
      {g_finish_pso, kDirectLightFinish, "DirectLightFinish"},
      {g_guide_pso, kDirectLightGuide, "DirectLightGuide"},
  };
  if (!compute::MakePipelines(device, g_root, pipelines, error)) {
    Shutdown();
    return false;
  }
  g_max_pixels = uint64_t{max_width} * max_height;
  g_plane_bytes = PlaneBytes(g_max_pixels);
  g_state = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, StateBytes(g_max_pixels),
                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  g_constants = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kConstantSlots} * 256u,
                                    D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  g_remap = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kRemapSlots} * kRemapWords * sizeof(uint32_t),
                                D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  if (g_state == nullptr || g_constants == nullptr || g_remap == nullptr) {
    if (error != nullptr) *error = "direct_light buffer allocation failed";
    Shutdown();
    return false;
  }
  g_state->SetName(L"FF7RT direct light state");
  g_constants->SetName(L"FF7RT direct light constants");
  g_remap->SetName(L"FF7RT direct light remap");
  if (FAILED(g_constants->Map(0, nullptr, reinterpret_cast<void**>(&g_constants_mapped))) ||
      FAILED(g_remap->Map(0, nullptr, reinterpret_cast<void**>(&g_remap_mapped)))) {
    if (error != nullptr) *error = "direct_light upload buffer Map failed";
    Shutdown();
    return false;
  }
  return true;
}

bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height, std::string* error) {
  std::lock_guard lock(g_state_mutex);
  if (g_pt_pso == nullptr || g_finish_pso == nullptr || device == nullptr || width == 0 || height == 0 ||
      width > kMaxDimW || height > kMaxDimH) {
    if (error != nullptr)
      *error = "direct_light cannot resize to " + std::to_string(width) + " x " + std::to_string(height);
    return false;
  }
  const uint64_t pixels = uint64_t{width} * height;
  if (g_state != nullptr && pixels <= g_max_pixels) return true;
  ID3D12Resource* made = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, StateBytes(pixels),
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (made == nullptr) {
    if (error != nullptr) *error = "direct_light state buffer resize failed";
    return false;
  }
  made->SetName(L"FF7RT direct light state");
  if (g_state) g_state->Release();
  g_state = made;
  g_max_pixels = pixels;
  g_plane_bytes = PlaneBytes(pixels);
  Collect();
  return true;
}

void Tick() {
  std::lock_guard lock(g_state_mutex);
  Collect();
}

void Shutdown() {
  std::lock_guard lock(g_state_mutex);
  if (g_constants != nullptr) {
    if (g_constants_mapped != nullptr) g_constants->Unmap(0, nullptr);
    g_constants->Release();
  }
  if (g_remap != nullptr) {
    if (g_remap_mapped != nullptr) g_remap->Unmap(0, nullptr);
    g_remap->Release();
  }
  if (g_state != nullptr) g_state->Release();
  for (auto& view : g_views) view = {};
  if (g_pt_pso != nullptr) g_pt_pso->Release();
  if (g_test_pso != nullptr) g_test_pso->Release();
  if (g_finish_pso != nullptr) g_finish_pso->Release();
  if (g_guide_pso != nullptr) g_guide_pso->Release();
  if (g_root != nullptr) g_root->Release();
  g_constants = g_remap = g_state = nullptr;
  g_constants_mapped = g_remap_mapped = nullptr;
  g_pt_pso = g_test_pso = g_finish_pso = g_guide_pso = nullptr;
  g_root = nullptr;

  g_remap_next.store(0, std::memory_order_relaxed);
  g_max_pixels = 0;
  g_plane_bytes = 0;
}

bool ready() {
  std::lock_guard lock(g_state_mutex);
  return g_state != nullptr && g_pt_pso != nullptr && g_finish_pso != nullptr;
}

struct Reservation {
  uint32_t slot = 0, plane_bytes = 0;
  uint64_t max_pixels = 0;
  ID3D12Resource* state = nullptr;
  ~Reservation() {
    std::lock_guard lock(g_state_mutex);
    auto& view = g_views[slot];
    if (view.state.Get() == state) view.reserved = false;
  }
};

Ticket Reserve(ID3D12GraphicsCommandList* list) {
  if (!list) return {};
  std::lock_guard lock(g_state_mutex);
  if (!g_state || !g_pt_pso || !g_finish_pso) return {};
  Collect();
  for (uint32_t i = 0; i < kViews; ++i) {
    auto& view = g_views[i];
    if (view.reserved || view.markers.progress.outstanding || view.markers.progress.Full()) continue;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> commands;
    if (FAILED(list->QueryInterface(IID_PPV_ARGS(&commands))) || !view.markers.Initialize(list)) return {};
    auto ticket = std::make_shared<Reservation>();
    ticket->slot = i;
    ticket->plane_bytes = g_plane_bytes;
    ticket->max_pixels = g_max_pixels;
    ticket->state = g_state;
    view.reserved = true;
    view.state = g_state;
    return ticket;
  }
  return {};
}

D3D12_GPU_VIRTUAL_ADDRESS UploadRemap(const uint32_t* remap, uint32_t count, const uint32_t* before, uint32_t now_count,
                                      const Ticket& ticket) {
  if (g_remap == nullptr || g_remap_mapped == nullptr || remap == nullptr || before == nullptr || count == 0 ||
      count > lamps::kMaxGiven || now_count > lamps::kMaxGiven)
    return 0;
  const uint32_t slot =
      ticket ? ticket->slot : kViews + g_remap_next.fetch_add(1, std::memory_order_relaxed) % (kRemapSlots - kViews);
  const uint64_t offset = uint64_t{slot} * kRemapWords * sizeof(uint32_t);
  memcpy(g_remap_mapped + offset, remap, size_t{count} * sizeof(uint32_t));
  memcpy(g_remap_mapped + offset + size_t{count} * sizeof(uint32_t), before, size_t{now_count} * sizeof(uint32_t));
  return g_remap->GetGPUVirtualAddress() + offset;
}

bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, std::string* why, Ticket ticket) {
  if (!ticket) ticket = Reserve(list);
  if (!ticket) {
    if (why) *why = "direct light state or GPU completion slot unavailable";
    return false;
  }
  const auto slot = ticket->slot;
  const auto plane_bytes = ticket->plane_bytes;
  const auto max_pixels = ticket->max_pixels;
  auto* state = ticket->state;
  ff7r::gpu::MarkRecording recording;
  {
    std::lock_guard lock(g_state_mutex);
    auto& markers = g_views[slot].markers;
    if (!recording.Begin(markers, list)) return false;
  }
  if (state == nullptr || g_pt_pso == nullptr || g_finish_pso == nullptr || list == nullptr) {
    if (why != nullptr) *why = "direct_light not initialized";
    return false;
  }
  if (in.width == 0 || in.height == 0 || uint64_t{in.width} * in.height > max_pixels) {
    if (why != nullptr) *why = "direct_light view exceeds allocated buffer";
    return false;
  }
  const bool test_mode = in.test_out != 0;
  if (test_mode && g_test_pso == nullptr) {
    if (why != nullptr) *why = "direct_light test shader not compiled in this build";
    return false;
  }
  if (in.view == 0 || in.tlas == 0 || in.fit == 0 || in.depth.ptr == 0 || in.gbuffer_a.ptr == 0 ||
      in.gbuffer_b.ptr == 0 || in.gbuffer_c.ptr == 0 || in.gbuffer_d.ptr == 0 || in.gbuffer_e.ptr == 0 ||
      in.ao.ptr == 0 || in.thin_film.ptr == 0 || (!test_mode && in.scene_color.ptr == 0)) {
    if (why != nullptr) *why = "direct_light missing required binding";
    return false;
  }

  ConstantsData c = {};
  c.normal_bias = in.normal_bias;
  c.normal_scale = in.normal_scale;
  c.light_bias = in.light_bias;
  c.hair = HairWord(in.hair_bias, in.hair_lets);
  c.alpha_records = in.alpha_limits[0];
  c.alpha_uv_slots = in.alpha_limits[1];
  c.alpha_mask_slots = in.alpha_limits[2];
  c.flags = (in.soft_lamp ? kFlagSoftLamp : 0u) | (in.soft_sun ? kFlagSoftSun : 0u) |
            (in.velocity.ptr != 0 ? kFlagVelocity : 0u) |
            (in.lamp_remap != 0 && in.prev_lamp_count > 0 ? kFlagRemap : 0u) | (in.has_sun ? kFlagHasSun : 0u) |
            (in.fresh ? kFlagFresh : 0u) | (in.sun_only ? kFlagSunOnly : 0u) | (in.no_ssao ? kFlagNoSsao : 0u) |
            (in.check_prev_fit ? kFlagCheckPrevFit : 0u) | (in.cut ? kFlagCut : 0u) |
            (in.sun_scaled ? kFlagSunScaled : 0u) | (in.level_map != nullptr ? kFlagLevelMap : 0u) |
            ((in.test_bits & 0xFFu) << kTestBitsShift) | (std::min(in.pairs, 3u) << kPairsShift);
  c.frame = in.frame;
  c.lamp_count = in.lamps != 0 ? in.lamp_count : 0u;
  c.width = in.width;
  c.height = in.height;
  c.plane_bytes = plane_bytes;
  c.lamp_clearance = in.lamp_clearance;
  c.pre_exposure = in.pre_exposure;
  c.prev_lamp_count = in.lamp_remap != 0 ? in.prev_lamp_count : 0u;
  c.test_accumulate = in.test_accumulate ? 1u : 0u;
  c.first_mover = in.first_mover;
  if (in.has_sun) memcpy(c.sun_rows, in.sun_rows, sizeof(c.sun_rows));

  memcpy(g_constants_mapped + uint64_t{slot} * 256u, &c, sizeof(c));
  const D3D12_GPU_VIRTUAL_ADDRESS cbv_va = g_constants->GetGPUVirtualAddress() + uint64_t{slot} * 256u;
  const D3D12_GPU_VIRTUAL_ADDRESS state_va = state->GetGPUVirtualAddress();
  const D3D12_GPU_VIRTUAL_ADDRESS dummy_srv = g_remap->GetGPUVirtualAddress();

  Transition(list, state, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (in.level_map != nullptr)
    Transition(list, in.level_map, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

  list->SetComputeRootSignature(g_root);
  list->SetComputeRootConstantBufferView(0, cbv_va);
  list->SetComputeRootConstantBufferView(1, in.view);
  list->SetComputeRootShaderResourceView(2, in.tlas);
  list->SetComputeRootShaderResourceView(3, in.records != 0 ? in.records : dummy_srv);
  list->SetComputeRootShaderResourceView(4, in.uv_soup != 0 ? in.uv_soup : dummy_srv);
  list->SetComputeRootShaderResourceView(5, in.masks != 0 ? in.masks : dummy_srv);
  list->SetComputeRootShaderResourceView(22, in.leaf_positions ? in.leaf_positions : dummy_srv);
  list->SetComputeRootShaderResourceView(6, in.lamps != 0 ? in.lamps : dummy_srv);
  list->SetComputeRootShaderResourceView(7, in.lamp_remap != 0 ? in.lamp_remap : dummy_srv);
  list->SetComputeRootUnorderedAccessView(8, state_va);
  list->SetComputeRootUnorderedAccessView(9, in.fit);
  list->SetComputeRootUnorderedAccessView(10, test_mode ? in.test_out : state_va);

  leaf::Pass native(list);
  const D3D12_GPU_DESCRIPTOR_HANDLE tables[] = {
      in.depth,      in.gbuffer_a, in.gbuffer_b,
      in.gbuffer_c,  in.gbuffer_d, in.gbuffer_e,
      in.ao,         in.thin_film, in.velocity.ptr != 0 ? in.velocity : in.depth,
      in.scene_color};
  native.Bind(1, tables, 23, !test_mode && in.leaf_positions != 0);
  for (UINT i = 0; i < std::size(tables) - (test_mode ? 1u : 0u); ++i)
    list->SetComputeRootDescriptorTable(11 + i, native.Use(i, tables[i]));
  list->SetComputeRootShaderResourceView(21,
                                         in.level_map != nullptr ? in.level_map->GetGPUVirtualAddress() : dummy_srv);

  list->SetPipelineState(test_mode ? g_test_pso : g_pt_pso);
  list->Dispatch((in.width + 7u) / 8u, (in.height + 7u) / 8u, 1u);
  compute::UavBarrier(list);

  list->SetPipelineState(g_guide_pso);
  list->Dispatch((in.width + 7u) / 8u, (in.height + 7u) / 8u, 1u);
  compute::UavBarrier(list);
  list->SetPipelineState(g_finish_pso);
  list->Dispatch(1u, 1u, 1u);
  compute::UavBarrier(list);

  Transition(list, state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (in.level_map != nullptr)
    Transition(list, in.level_map, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  return true;
}

}  // namespace ff7rt::direct_light
