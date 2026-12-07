// SPDX-License-Identifier: MIT

#include "direct_light.hpp"

#include <algorithm>
#include <cstring>

#include "compute.hpp"
#include "kDirectLightFinish.h"
#include "kDirectLightPT.h"
#include "kDirectLightTest.h"
#include "lamps.hpp"

namespace ff7rt::direct_light {
namespace {

constexpr uint32_t kFlagSoftLamp = 1u << 0;
constexpr uint32_t kFlagSoftSun = 1u << 1;
constexpr uint32_t kFlagTemporal = 1u << 2;
constexpr uint32_t kFlagVelocity = 1u << 3;
constexpr uint32_t kFlagRemap = 1u << 4;
constexpr uint32_t kFlagHasSun = 1u << 5;
constexpr uint32_t kFlagFresh = 1u << 6;
constexpr uint32_t kFlagNoPermute = 1u << 7;
constexpr uint32_t kFlagSunOnly = 1u << 8;
constexpr uint32_t kFlagNoSsao = 1u << 9;
constexpr uint32_t kFlagNoGlossyRis = 1u << 10;

constexpr uint32_t kHistoryEntryBytes = 20;
constexpr uint32_t kConstantSlots = 128;
constexpr uint32_t kRemapSlots = 64;

struct ConstantsData {
  float normal_bias, normal_scale, light_bias, hair_bias;
  uint32_t alpha_records, alpha_uv_slots, alpha_mask_slots, flags;
  uint32_t frame, lamp_count, di_candidates, width;
  uint32_t height, history_stride_bytes;
  float di_m_cap, lamp_clearance;
  float pre_exposure;
  uint32_t prev_lamp_count, test_accumulate, pad0;
  float sun_rows[28];
};
static_assert(sizeof(ConstantsData) <= 256, "DirectLight constants fit in one 256-byte CBV slot");

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_pt_pso = nullptr;
ID3D12PipelineState* g_test_pso = nullptr;
ID3D12PipelineState* g_finish_pso = nullptr;
ID3D12Resource* g_state = nullptr;
ID3D12Resource* g_constants = nullptr;
uint8_t* g_constants_mapped = nullptr;
uint32_t g_constants_next = 0;
ID3D12Resource* g_remap = nullptr;
uint8_t* g_remap_mapped = nullptr;
uint32_t g_remap_next = 0;
uint64_t g_max_pixels = 0;
uint32_t g_history_stride = 0;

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

  D3D12_ROOT_PARAMETER params[21] = {};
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

  D3D12_ROOT_SIGNATURE_DESC desc = {};
  desc.NumParameters = 21;
  desc.pParameters = params;
  ID3DBlob* blob = nullptr;
  ID3DBlob* err_blob = nullptr;
  const HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err_blob);
  if (FAILED(hr) || blob == nullptr) {
    if (error != nullptr)
      *error = err_blob != nullptr ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()),
                                                 err_blob->GetBufferSize())
                                   : "D3D12SerializeRootSignature failed";
    if (err_blob != nullptr) err_blob->Release();
    if (blob != nullptr) blob->Release();
    return nullptr;
  }
  if (err_blob != nullptr) err_blob->Release();
  ID3D12RootSignature* root = nullptr;
  const HRESULT made = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                   IID_PPV_ARGS(&root));
  blob->Release();
  if (FAILED(made)) {
    if (error != nullptr) *error = "CreateRootSignature failed";
    return nullptr;
  }
  return root;
}

ID3D12PipelineState* MakePso(ID3D12Device* device, const unsigned char* code, size_t size, const char* name,
                             std::string* error) {
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = g_root;
  desc.CS = {code, size};
  ID3D12PipelineState* pso = nullptr;
  if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso)))) {
    if (error != nullptr) *error = std::string("CreateComputePipelineState failed for ") + name;
    return nullptr;
  }
  return pso;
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

}  // namespace

bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error) {
  Shutdown();
  if (device == nullptr || max_width == 0 || max_height == 0) return false;
  g_root = MakeRootSignature(device, error);
  if (g_root == nullptr) return false;
  g_pt_pso = MakePso(device, kDirectLightPT, sizeof(kDirectLightPT), "DirectLightPT", error);
  g_test_pso = MakePso(device, kDirectLightTest, sizeof(kDirectLightTest), "DirectLightTest", error);
  g_finish_pso = MakePso(device, kDirectLightFinish, sizeof(kDirectLightFinish), "DirectLightFinish", error);
  if (g_pt_pso == nullptr || g_test_pso == nullptr || g_finish_pso == nullptr) {
    Shutdown();
    return false;
  }
  g_max_pixels = uint64_t{max_width} * max_height;
  g_history_stride = static_cast<uint32_t>((g_max_pixels * kHistoryEntryBytes + 15u) & ~15u);
  const uint64_t state_bytes = 128u + uint64_t{g_history_stride} * 2u;
  g_state = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, state_bytes,
                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  g_constants = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kConstantSlots} * 256u,
                                    D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  g_remap = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD,
                                uint64_t{kRemapSlots} * lamps::kMaxGiven * sizeof(uint32_t), D3D12_RESOURCE_FLAG_NONE,
                                D3D12_RESOURCE_STATE_GENERIC_READ);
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

void Shutdown() {
  if (g_constants != nullptr) {
    if (g_constants_mapped != nullptr) g_constants->Unmap(0, nullptr);
    g_constants->Release();
  }
  if (g_remap != nullptr) {
    if (g_remap_mapped != nullptr) g_remap->Unmap(0, nullptr);
    g_remap->Release();
  }
  if (g_state != nullptr) g_state->Release();
  if (g_pt_pso != nullptr) g_pt_pso->Release();
  if (g_test_pso != nullptr) g_test_pso->Release();
  if (g_finish_pso != nullptr) g_finish_pso->Release();
  if (g_root != nullptr) g_root->Release();
  g_constants = g_remap = g_state = nullptr;
  g_constants_mapped = g_remap_mapped = nullptr;
  g_pt_pso = g_test_pso = g_finish_pso = nullptr;
  g_root = nullptr;
  g_constants_next = g_remap_next = 0;
  g_max_pixels = 0;
  g_history_stride = 0;
}

bool ready() { return g_state != nullptr && g_pt_pso != nullptr && g_finish_pso != nullptr; }

D3D12_GPU_VIRTUAL_ADDRESS UploadRemap(const uint32_t* remap, uint32_t count) {
  if (g_remap == nullptr || g_remap_mapped == nullptr || remap == nullptr || count == 0) return 0;
  const uint32_t n = std::min(count, lamps::kMaxGiven);
  const uint32_t slot = g_remap_next;
  g_remap_next = (g_remap_next + 1) % kRemapSlots;
  const uint64_t offset = uint64_t{slot} * lamps::kMaxGiven * sizeof(uint32_t);
  memcpy(g_remap_mapped + offset, remap, size_t{n} * sizeof(uint32_t));
  return g_remap->GetGPUVirtualAddress() + offset;
}

bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, std::string* why) {
  if (!ready() || list == nullptr) {
    if (why != nullptr) *why = "direct_light not initialized";
    return false;
  }
  if (in.width == 0 || in.height == 0 || uint64_t{in.width} * in.height > g_max_pixels) {
    if (why != nullptr) *why = "direct_light view exceeds allocated buffer";
    return false;
  }
  const bool test_mode = in.test_out != 0;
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
  c.hair_bias = in.hair_bias;
  c.alpha_records = in.alpha_limits[0];
  c.alpha_uv_slots = in.alpha_limits[1];
  c.alpha_mask_slots = in.alpha_limits[2];
  c.flags = (in.soft_lamp ? kFlagSoftLamp : 0u) | (in.soft_sun ? kFlagSoftSun : 0u) |
            (in.temporal ? kFlagTemporal : 0u) | (in.velocity.ptr != 0 ? kFlagVelocity : 0u) |
            (in.lamp_remap != 0 && in.prev_lamp_count > 0 ? kFlagRemap : 0u) | (in.has_sun ? kFlagHasSun : 0u) |
            (in.fresh ? kFlagFresh : 0u) | (in.no_permute ? kFlagNoPermute : 0u) | (in.sun_only ? kFlagSunOnly : 0u) |
            (in.no_ssao ? kFlagNoSsao : 0u) | (in.no_glossy_ris ? kFlagNoGlossyRis : 0u);
  c.frame = in.frame;
  c.lamp_count = in.lamps != 0 ? in.lamp_count : 0u;
  c.di_candidates = in.di_candidates;
  c.width = in.width;
  c.height = in.height;
  c.history_stride_bytes = g_history_stride;
  c.di_m_cap = in.di_m_cap;
  c.lamp_clearance = in.lamp_clearance;
  c.pre_exposure = in.pre_exposure;
  c.prev_lamp_count = in.lamp_remap != 0 ? in.prev_lamp_count : 0u;
  c.test_accumulate = in.test_accumulate ? 1u : 0u;
  if (in.has_sun) memcpy(c.sun_rows, in.sun_rows, sizeof(c.sun_rows));

  const uint32_t slot = g_constants_next;
  g_constants_next = (g_constants_next + 1) % kConstantSlots;
  memcpy(g_constants_mapped + uint64_t{slot} * 256u, &c, sizeof(c));
  const D3D12_GPU_VIRTUAL_ADDRESS cbv_va = g_constants->GetGPUVirtualAddress() + uint64_t{slot} * 256u;
  const D3D12_GPU_VIRTUAL_ADDRESS state_va = g_state->GetGPUVirtualAddress();
  const D3D12_GPU_VIRTUAL_ADDRESS dummy_srv = g_remap->GetGPUVirtualAddress();

  Transition(list, g_state, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

  list->SetComputeRootSignature(g_root);
  list->SetComputeRootConstantBufferView(0, cbv_va);
  list->SetComputeRootConstantBufferView(1, in.view);
  list->SetComputeRootShaderResourceView(2, in.tlas);
  list->SetComputeRootShaderResourceView(3, in.records != 0 ? in.records : dummy_srv);
  list->SetComputeRootShaderResourceView(4, in.uv_soup != 0 ? in.uv_soup : dummy_srv);
  list->SetComputeRootShaderResourceView(5, in.masks != 0 ? in.masks : dummy_srv);
  list->SetComputeRootShaderResourceView(6, in.lamps != 0 ? in.lamps : dummy_srv);
  list->SetComputeRootShaderResourceView(7, in.lamp_remap != 0 ? in.lamp_remap : dummy_srv);
  list->SetComputeRootUnorderedAccessView(8, state_va);
  list->SetComputeRootUnorderedAccessView(9, in.fit);
  list->SetComputeRootUnorderedAccessView(10, test_mode ? in.test_out : state_va);

  list->SetComputeRootDescriptorTable(11, in.depth);
  list->SetComputeRootDescriptorTable(12, in.gbuffer_a);
  list->SetComputeRootDescriptorTable(13, in.gbuffer_b);
  list->SetComputeRootDescriptorTable(14, in.gbuffer_c);
  list->SetComputeRootDescriptorTable(15, in.gbuffer_d);
  list->SetComputeRootDescriptorTable(16, in.gbuffer_e);
  list->SetComputeRootDescriptorTable(17, in.ao);
  list->SetComputeRootDescriptorTable(18, in.thin_film);
  list->SetComputeRootDescriptorTable(19, in.velocity.ptr != 0 ? in.velocity : in.depth);
  if (!test_mode) list->SetComputeRootDescriptorTable(20, in.scene_color);

  list->SetPipelineState(test_mode ? g_test_pso : g_pt_pso);
  list->Dispatch((in.width + 7u) / 8u, (in.height + 7u) / 8u, 1u);
  compute::UavBarrier(list);

  list->SetPipelineState(g_finish_pso);
  list->Dispatch(1u, 1u, 1u);
  compute::UavBarrier(list);

  Transition(list, g_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  return true;
}

}  // namespace ff7rt::direct_light
