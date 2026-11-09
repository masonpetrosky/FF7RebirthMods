// SPDX-License-Identifier: MIT

#include "draws.hpp"

#include <vector>

#include "compute.hpp"
#include "kDrawCharacterInstance.h"
#include "kDrawClearCounters.h"
#include "kDrawCopyMask.h"
#include "kDrawGeometry.h"
#include "kDrawGeometrySkinned.h"
#include "kDrawPropInstances.h"

namespace ff7rt::draws {
namespace {

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_geometry = nullptr;  // props
ID3D12PipelineState* g_skinned = nullptr;   // characters
ID3D12PipelineState* g_character = nullptr;
ID3D12PipelineState* g_props = nullptr;
ID3D12PipelineState* g_clear = nullptr;
ID3D12PipelineState* g_copy_mask = nullptr;

constexpr UINT kConstants = 22;
// Root parameters (draw_geometry.hlsl's registers).
enum : UINT {
  kIndices, kPositions, kSkin, kBones, kScene, kPrimitive, kView, kSoup, kInstances, kCounters, kConsts,
  kUvs, kMaskTexture, kSoupUv, kMasks, kRecords, kParams
};

D3D12_ROOT_PARAMETER1 RootView(D3D12_ROOT_PARAMETER_TYPE type, UINT reg) {
  D3D12_ROOT_PARAMETER1 p = {};
  p.ParameterType = type;
  p.Descriptor.ShaderRegister = reg;
  p.Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  return p;
}

uint32_t Layout(uint32_t index_at, uint32_t weight_at, uint32_t extra_index_at, uint32_t extra_weight_at) {
  return (index_at & 0xFF) | (weight_at & 0xFF) << 8 | (extra_index_at & 0xFF) << 16 | (extra_weight_at & 0xFF) << 24;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  // Three one-descriptor tables (the game's own descriptors: volatile), then root views and constants.
  const D3D12_DESCRIPTOR_RANGE1 ranges[3] = {
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 4, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 6, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0}};
  std::vector<D3D12_ROOT_PARAMETER1> params(kParams);
  params[kIndices] = RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0);
  params[kPositions] = RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1);
  params[kSkin] = RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 2);
  for (UINT t = 0; t < 2; ++t) {
    D3D12_ROOT_PARAMETER1& p = params[kBones + t];
    p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p.DescriptorTable.NumDescriptorRanges = 1;
    p.DescriptorTable.pDescriptorRanges = &ranges[t];
    p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  params[kPrimitive] = RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0);
  params[kView] = RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1);
  params[kSoup] = RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0);
  params[kInstances] = RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1);
  params[kCounters] = RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2);
  params[kConsts].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[kConsts].Constants.ShaderRegister = 2;
  params[kConsts].Constants.Num32BitValues = kConstants;
  params[kConsts].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[kUvs] = RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5);
  params[kMaskTexture].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[kMaskTexture].DescriptorTable.NumDescriptorRanges = 1;
  params[kMaskTexture].DescriptorTable.pDescriptorRanges = &ranges[2];
  params[kMaskTexture].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[kSoupUv] = RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3);
  params[kMasks] = RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 4);
  params[kRecords] = RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 5);
  // The masks are sampled bilinearly with wrapping, as the game's View_SharedAnisotropic4XWrappedSampler wraps.
  D3D12_STATIC_SAMPLER_DESC sampler = {};
  sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
  sampler.MaxLOD = D3D12_FLOAT32_MAX;
  sampler.ShaderRegister = 0;
  sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = static_cast<UINT>(params.size());
  desc.Desc_1_1.pParameters = params.data();
  desc.Desc_1_1.NumStaticSamplers = 1;
  desc.Desc_1_1.pStaticSamplers = &sampler;
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = std::string("draws root signature: ") +
             (message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "serialize failed");
    compute::Release(message);
    return false;
  }
  const HRESULT hr =
      device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_root));
  blob->Release();
  if (FAILED(hr)) {
    *error = "CreateRootSignature (draws) failed";
    return false;
  }
  g_geometry = compute::MakePipeline(device, g_root, kDrawGeometry, sizeof(kDrawGeometry), "draw geometry", error);
  g_skinned = compute::MakePipeline(device, g_root, kDrawGeometrySkinned, sizeof(kDrawGeometrySkinned),
                                    "skinned geometry", error);
  g_character = compute::MakePipeline(device, g_root, kDrawCharacterInstance, sizeof(kDrawCharacterInstance),
                                      "character instance", error);
  g_props = compute::MakePipeline(device, g_root, kDrawPropInstances, sizeof(kDrawPropInstances), "prop instances",
                                  error);
  g_clear = compute::MakePipeline(device, g_root, kDrawClearCounters, sizeof(kDrawClearCounters), "draw counters clear",
                                  error);
  g_copy_mask = compute::MakePipeline(device, g_root, kDrawCopyMask, sizeof(kDrawCopyMask), "draw mask copy", error);
  return ready();
}

bool ready() {
  return g_geometry != nullptr && g_skinned != nullptr && g_character != nullptr && g_props != nullptr &&
         g_clear != nullptr && g_copy_mask != nullptr;
}

void Shutdown() {
  for (IUnknown* p : {static_cast<IUnknown*>(g_geometry), static_cast<IUnknown*>(g_skinned),
                      static_cast<IUnknown*>(g_character), static_cast<IUnknown*>(g_props),
                      static_cast<IUnknown*>(g_clear), static_cast<IUnknown*>(g_copy_mask),
                      static_cast<IUnknown*>(g_root)})
    compute::Release(p);
  g_geometry = g_skinned = g_character = g_props = g_clear = g_copy_mask = nullptr;
  g_root = nullptr;
}

void RecordClearCounters(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS counters, uint32_t offset,
                         uint32_t dwords) {
  if (dwords == 0) return;
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(g_clear);
  list->SetComputeRootUnorderedAccessView(kCounters, counters);
  const uint32_t constants[kConstants] = {0, dwords, 0, 0, 0, 0, 0, 0, 0, offset, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
  list->Dispatch((dwords + 63) / 64, 1, 1);
}

void RecordGeometry(ID3D12GraphicsCommandList* list, const Geometry& g, const Outputs& out) {
  const bool skinned = g.skin_stride != 0;
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(skinned ? g_skinned : g_geometry);
  list->SetComputeRootShaderResourceView(kIndices, g.indices);
  list->SetComputeRootShaderResourceView(kPositions, g.positions);
  if (skinned) {
    list->SetComputeRootShaderResourceView(kSkin, g.skin);
    list->SetComputeRootDescriptorTable(kBones, g.bones);
  }
  list->SetComputeRootUnorderedAccessView(kSoup, out.soup);
  list->SetComputeRootUnorderedAccessView(kCounters, out.counters);
  const bool uvs = g.uvs != 0 && g.uv_stride != 0 && out.soup_uv != 0;
  if (uvs) {
    list->SetComputeRootShaderResourceView(kUvs, g.uvs);
    list->SetComputeRootUnorderedAccessView(kSoupUv, out.soup_uv);
  }
  const uint32_t constants[kConstants] = {
      g.index_byte_offset, g.index_count, g.index_size, static_cast<uint32_t>(g.base_vertex), g.vertex_count,
      g.skin_stride, Layout(g.index_at, g.weight_at, g.extra_index_at, g.extra_weight_at), out.soup_first,
      out.soup_triangles, out.counters_offset, 0, 0, 0, 0, 0, 0, g.index_bytes, skinned ? g.skin_bytes : 0,
      uvs ? g.uv_stride : 0, uvs ? g.uv_bytes : 0, 0, 0};
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
  list->Dispatch((g.index_count / 3 + 63) / 64, 1, 1);
}

namespace {

void InstanceConstants(ID3D12GraphicsCommandList* list, const Instances& in, uint32_t skin_bytes) {
  // A masked section's record goes with its instances (mask_record 0: none written).
  const bool record = in.records != 0 && in.mask_record != 0;
  if (record) list->SetComputeRootUnorderedAccessView(kRecords, in.records);
  const uint32_t constants[kConstants] = {0, 0, 0, 0, 0, 0, 0, record ? in.soup_first : 0, 0, 0, in.first,
                                          static_cast<uint32_t>(in.blas), static_cast<uint32_t>(in.blas >> 32),
                                          (in.id & 0xFFFFFFu) | (in.mask << 24), in.id_stride, in.count, 0,
                                          skin_bytes, 0, 0, 0, record ? in.mask_record : 0};
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
}

}  // namespace

void RecordCharacterInstance(ID3D12GraphicsCommandList* list, const Instances& in) {
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(g_character);
  list->SetComputeRootConstantBufferView(kPrimitive, in.primitive);
  list->SetComputeRootConstantBufferView(kView, in.view);
  list->SetComputeRootUnorderedAccessView(kInstances, in.instances);
  InstanceConstants(list, in, 0);
  list->Dispatch(1, 1, 1);
}

uint32_t RecordCopyMask(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE mask,
                        D3D12_GPU_VIRTUAL_ADDRESS masks, uint32_t slot) {
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(g_copy_mask);
  list->SetComputeRootDescriptorTable(kMaskTexture, mask);
  list->SetComputeRootUnorderedAccessView(kMasks, masks);
  uint32_t constants[kConstants] = {};
  constants[20] = slot;  // mask_slot
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
  list->Dispatch(kMaskGrid * kMaskGrid / 32 / 64, 1, 1);
  return 0xC0000000u | (kMaskGrid - 1) << 21 | (kMaskGrid - 1) << 12 | (slot & 0xFFFu);
}

void RecordPropInstances(ID3D12GraphicsCommandList* list, const Instances& in) {
  if (in.count == 0) return;
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(g_props);
  list->SetComputeRootShaderResourceView(kSkin, in.ids);
  list->SetComputeRootDescriptorTable(kScene, in.scene);
  list->SetComputeRootConstantBufferView(kView, in.view);
  list->SetComputeRootUnorderedAccessView(kInstances, in.instances);
  InstanceConstants(list, in, in.id_bytes);
  list->Dispatch((in.count + 63) / 64, 1, 1);
}

}  // namespace ff7rt::draws
