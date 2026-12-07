// SPDX-License-Identifier: MIT

#include "draws.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#include "compute.hpp"
#include "kDrawBatchInstances.h"
#include "kDrawClearCounters.h"
#include "kDrawCopyMask.h"
#include "kDrawGeometry.h"
#include "kDrawGeometrySkinned.h"
#include "kDrawStageBones.h"
#include "kDrawStageScene.h"

namespace ff7rt::draws {
namespace {

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_geometry = nullptr;  // props
ID3D12PipelineState* g_skinned = nullptr;   // characters
ID3D12PipelineState* g_instances = nullptr;
ID3D12PipelineState* g_clear = nullptr;
ID3D12PipelineState* g_copy_mask = nullptr;
ID3D12PipelineState* g_stage_bones = nullptr;
ID3D12PipelineState* g_stage_scene = nullptr;

constexpr UINT kConstants = 22;
// Root parameters (draw_geometry.hlsl's registers).
enum : UINT {
  kIndices, kPositions, kSkin, kBones, kScene, kPrimitive, kView, kSoup, kInstances, kCounters, kConsts,
  kUvs, kMaskTexture, kSoupUv, kMasks, kRecords, kStageOut, kStaged, kItems, kAlbedoRecords, kParams
};
// Constants (draw_geometry.hlsl's Constants), by index.
enum : uint32_t {
  kIndexCount = 1, kCountersOffset = 9, kInstanceFirst = 10, kIdStride = 11, kInstanceCount = 12, kSkinBytes = 14,
  kMaskSlot = 17, kStageOffset = 18, kStageStamp = 19, kStageRows = 20, kStageFlags = 21
};
constexpr uint32_t kFresh = 1, kNoPrimitive = 1;  // draw_geometry.hlsl

uint32_t Layout(uint32_t index_at, uint32_t weight_at, uint32_t extra_index_at, uint32_t extra_weight_at) {
  return (index_at & 0xFF) | (weight_at & 0xFF) << 8 | (extra_index_at & 0xFF) << 16 | (extra_weight_at & 0xFF) << 24;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  // Three one-descriptor tables (the game's own descriptors, read only by the stage passes and CopyMask: volatile),
  // then root views and constants.
  const D3D12_DESCRIPTOR_RANGE1 ranges[3] = {
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 4, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 6, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0}};
  std::vector<D3D12_ROOT_PARAMETER1> params(kParams);
  params[kIndices] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0);
  params[kPositions] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1);
  params[kSkin] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 2);
  for (UINT t = 0; t < 2; ++t) params[kBones + t] = compute::RootTable(&ranges[t]);
  params[kPrimitive] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0);
  params[kView] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1);
  params[kSoup] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0);
  params[kInstances] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1);
  params[kCounters] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2);
  params[kConsts] = compute::RootConstants(2, 0, kConstants);
  params[kUvs] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5);
  params[kMaskTexture] = compute::RootTable(&ranges[2]);
  params[kSoupUv] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3);
  params[kMasks] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 4);
  params[kRecords] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 5);
  params[kStageOut] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 6);
  params[kStaged] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 7);
  params[kItems] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 8);
  params[kAlbedoRecords] = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 7);
  // The masks are sampled bilinearly with wrapping, as the game's View_SharedAnisotropic4XWrappedSampler wraps.
  D3D12_STATIC_SAMPLER_DESC sampler = {};
  sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
  sampler.MaxLOD = D3D12_FLOAT32_MAX;
  sampler.ShaderRegister = 0;
  sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  g_root = compute::MakeRootSignature(device, params, "draws", error, D3D12_ROOT_SIGNATURE_FLAG_NONE, &sampler);
  if (g_root == nullptr) return false;
  g_geometry = compute::MakePipeline(device, g_root, kDrawGeometry, sizeof(kDrawGeometry), "draw geometry", error);
  g_skinned = compute::MakePipeline(device, g_root, kDrawGeometrySkinned, sizeof(kDrawGeometrySkinned),
                                    "skinned geometry", error);
  g_instances = compute::MakePipeline(device, g_root, kDrawBatchInstances, sizeof(kDrawBatchInstances),
                                      "batch instances", error);
  g_clear = compute::MakePipeline(device, g_root, kDrawClearCounters, sizeof(kDrawClearCounters), "draw counters clear",
                                  error);
  g_copy_mask = compute::MakePipeline(device, g_root, kDrawCopyMask, sizeof(kDrawCopyMask), "draw mask copy", error);
  g_stage_bones = compute::MakePipeline(device, g_root, kDrawStageBones, sizeof(kDrawStageBones), "bones staging",
                                        error);
  g_stage_scene = compute::MakePipeline(device, g_root, kDrawStageScene, sizeof(kDrawStageScene), "GPU scene staging",
                                        error);
  return ready();
}

bool ready() {
  return g_geometry != nullptr && g_skinned != nullptr && g_instances != nullptr && g_clear != nullptr &&
         g_copy_mask != nullptr && g_stage_bones != nullptr && g_stage_scene != nullptr;
}

void Shutdown() {
  for (IUnknown* p : {static_cast<IUnknown*>(g_geometry), static_cast<IUnknown*>(g_skinned),
                      static_cast<IUnknown*>(g_instances), static_cast<IUnknown*>(g_clear),
                      static_cast<IUnknown*>(g_copy_mask), static_cast<IUnknown*>(g_stage_bones),
                      static_cast<IUnknown*>(g_stage_scene), static_cast<IUnknown*>(g_root)})
    compute::Release(p);
  g_geometry = g_skinned = g_instances = g_clear = g_copy_mask = g_stage_bones = g_stage_scene = nullptr;
  g_root = nullptr;
}

void RecordClearCounters(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS counters, uint32_t offset,
                         uint32_t dwords) {
  if (dwords == 0) return;
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(g_clear);
  list->SetComputeRootUnorderedAccessView(kCounters, counters);
  uint32_t constants[kConstants] = {};
  constants[kIndexCount] = dwords;  // the dwords
  constants[kCountersOffset] = offset;
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
  list->Dispatch((dwords + 63) / 64, 1, 1);
}

void RecordStageBones(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE bones,
                      D3D12_GPU_VIRTUAL_ADDRESS primitive, D3D12_GPU_VIRTUAL_ADDRESS view, const Stage& stage) {
  StageBatch batch;
  RecordStageBonesBatched(list, &batch, bones, primitive, view, stage);
}

void RecordStageBonesBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, D3D12_GPU_DESCRIPTOR_HANDLE bones,
                             D3D12_GPU_VIRTUAL_ADDRESS primitive, D3D12_GPU_VIRTUAL_ADDRESS view, const Stage& stage) {
  if (stage.rows == 0) return;  // nothing staged: the slot keeps no stamp (a refit keeps the pose, an instance unhit)
  if (!batch->root_set) {
    list->SetComputeRootSignature(g_root);
    batch->root_set = true;
  }
  if (batch->stage_out != stage.buffer) {
    list->SetComputeRootUnorderedAccessView(kStageOut, stage.buffer);
    batch->stage_out = stage.buffer;
  }
  if (batch->pso != g_stage_bones) {
    list->SetPipelineState(g_stage_bones);
    batch->pso = g_stage_bones;
  }
  list->SetComputeRootDescriptorTable(kBones, bones);
  if (primitive != 0 && batch->primitive != primitive) {
    list->SetComputeRootConstantBufferView(kPrimitive, primitive);
    batch->primitive = primitive;
  }
  if (batch->view != view) {
    list->SetComputeRootConstantBufferView(kView, view);
    batch->view = view;
  }
  const uint32_t c[4] = {stage.offset, stage.stamp, stage.rows, primitive == 0 ? kNoPrimitive : 0u};
  list->SetComputeRoot32BitConstants(kConsts, 4, c, kStageOffset);
  list->Dispatch((stage.rows + 63) / 64, 1, 1);
}

void RecordStageScene(ID3D12GraphicsCommandList* list, const SceneDraw& draw, const Stage& stage) {
  StageBatch batch;
  RecordStageSceneBatched(list, &batch, draw, stage);
}

void RecordStageSceneBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, const SceneDraw& draw,
                             const Stage& stage) {
  if (!batch->root_set) {
    list->SetComputeRootSignature(g_root);
    batch->root_set = true;
  }
  if (batch->stage_out != stage.buffer) {
    list->SetComputeRootUnorderedAccessView(kStageOut, stage.buffer);
    batch->stage_out = stage.buffer;
  }
  if (batch->pso != g_stage_scene) {
    list->SetPipelineState(g_stage_scene);
    batch->pso = g_stage_scene;
  }
  list->SetComputeRootShaderResourceView(kSkin, draw.ids);
  list->SetComputeRootDescriptorTable(kScene, draw.scene);
  if (batch->view != draw.view) {
    list->SetComputeRootConstantBufferView(kView, draw.view);
    batch->view = draw.view;
  }
  const uint32_t c0[4] = {draw.id_stride, draw.count, 0u, draw.id_bytes};
  list->SetComputeRoot32BitConstants(kConsts, 4, c0, kIdStride);
  const uint32_t c1[2] = {stage.offset, stage.stamp};
  list->SetComputeRoot32BitConstants(kConsts, 2, c1, kStageOffset);
  list->Dispatch((std::max(draw.count, 1u) + 63) / 64, 1, 1);  // one thread at least: the header
}

namespace {

// A geometry pass's constants (draw_geometry.hlsl's Constants), whether it reads UVs, and its thread groups.
bool GeometryConstants(const Geometry& g, const Outputs& out, const Stage& staged, bool fresh,
                       uint32_t (&constants)[kConstants]) {
  const bool skinned = g.skin_stride != 0;
  const bool uvs = g.uvs != 0 && g.uv_stride != 0 && out.soup_uv != 0;
  const uint32_t c[kConstants] = {
      g.index_byte_offset, g.index_count, g.index_size, static_cast<uint32_t>(g.base_vertex), g.vertex_count,
      g.skin_stride, Layout(g.index_at, g.weight_at, g.extra_index_at, g.extra_weight_at), out.soup_first,
      out.soup_triangles, out.counters_offset, 0, 0, 0, g.index_bytes, skinned ? g.skin_bytes : 0,
      uvs ? g.uv_stride : 0, uvs ? g.uv_bytes : 0, 0, staged.offset, staged.stamp, staged.rows, fresh ? kFresh : 0};
  memcpy(constants, c, sizeof(c));
  return uvs;
}

}  // namespace

void RecordGeometry(ID3D12GraphicsCommandList* list, const Geometry& g, const Outputs& out, const Stage& staged,
                    bool fresh) {
  const bool skinned = g.skin_stride != 0;
  uint32_t constants[kConstants];
  const bool uvs = GeometryConstants(g, out, staged, fresh, constants);
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(skinned ? g_skinned : g_geometry);
  list->SetComputeRootShaderResourceView(kIndices, g.indices);
  list->SetComputeRootShaderResourceView(kPositions, g.positions);
  if (skinned) {
    list->SetComputeRootShaderResourceView(kSkin, g.skin);
    list->SetComputeRootShaderResourceView(kStaged, staged.buffer);
  }
  list->SetComputeRootUnorderedAccessView(kSoup, out.soup);
  list->SetComputeRootUnorderedAccessView(kCounters, out.counters);
  if (uvs) {
    list->SetComputeRootShaderResourceView(kUvs, g.uvs);
    list->SetComputeRootUnorderedAccessView(kSoupUv, out.soup_uv);
  }
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
  list->Dispatch((g.index_count / 3 + 63) / 64, 1, 1);
}

void BeginGeometryBatch(ID3D12GraphicsCommandList* list, const Outputs& shared, D3D12_GPU_VIRTUAL_ADDRESS staged) {
  list->SetComputeRootSignature(g_root);
  list->SetComputeRootShaderResourceView(kStaged, staged);
  list->SetComputeRootUnorderedAccessView(kSoup, shared.soup);
  list->SetComputeRootUnorderedAccessView(kCounters, shared.counters);
  list->SetComputeRootUnorderedAccessView(kSoupUv, shared.soup_uv);
}

void SetGeometryKind(ID3D12GraphicsCommandList* list, bool skinned) {
  list->SetPipelineState(skinned ? g_skinned : g_geometry);
}

void RecordBatchGeometry(ID3D12GraphicsCommandList* list, const Geometry& g, const Outputs& out, const Stage& staged,
                         bool fresh) {
  uint32_t constants[kConstants];
  const bool uvs = GeometryConstants(g, out, staged, fresh, constants);
  list->SetComputeRootShaderResourceView(kIndices, g.indices);
  list->SetComputeRootShaderResourceView(kPositions, g.positions);
  if (g.skin_stride != 0) list->SetComputeRootShaderResourceView(kSkin, g.skin);
  if (uvs) list->SetComputeRootShaderResourceView(kUvs, g.uvs);
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
  list->Dispatch((g.index_count / 3 + 63) / 64, 1, 1);
}

void RecordInstances(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS items, uint32_t item_count,
                     D3D12_GPU_VIRTUAL_ADDRESS instances, uint32_t first, uint32_t instance_count,
                     D3D12_GPU_VIRTUAL_ADDRESS staged, D3D12_GPU_VIRTUAL_ADDRESS records,
                     D3D12_GPU_VIRTUAL_ADDRESS albedo_records, D3D12_GPU_VIRTUAL_ADDRESS counters,
                     uint32_t guard_offset) {
  if (item_count == 0 || instance_count == 0) return;
  list->SetComputeRootSignature(g_root);
  list->SetPipelineState(g_instances);
  list->SetComputeRootShaderResourceView(kItems, items);
  list->SetComputeRootShaderResourceView(kStaged, staged);
  list->SetComputeRootUnorderedAccessView(kInstances, instances);
  list->SetComputeRootUnorderedAccessView(kCounters, counters);
  if (records != 0) list->SetComputeRootUnorderedAccessView(kRecords, records);
  if (albedo_records != 0) list->SetComputeRootUnorderedAccessView(kAlbedoRecords, albedo_records);
  uint32_t constants[kConstants] = {};
  constants[kIndexCount] = item_count;
  constants[kCountersOffset] = guard_offset;
  constants[kInstanceFirst] = first;
  constants[kInstanceCount] = instance_count;
  list->SetComputeRoot32BitConstants(kConsts, kConstants, constants, 0);
  list->Dispatch((instance_count + 63) / 64, 1, 1);
}

uint32_t RecordCopyMask(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE mask,
                        D3D12_GPU_VIRTUAL_ADDRESS masks, uint32_t slot) {
  StageBatch batch;
  return RecordCopyMaskBatched(list, &batch, mask, masks, slot);
}

uint32_t RecordCopyMaskBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, D3D12_GPU_DESCRIPTOR_HANDLE mask,
                               D3D12_GPU_VIRTUAL_ADDRESS masks, uint32_t slot) {
  if (!batch->root_set) {
    list->SetComputeRootSignature(g_root);
    batch->root_set = true;
  }
  if (batch->pso != g_copy_mask) {
    list->SetPipelineState(g_copy_mask);
    batch->pso = g_copy_mask;
  }
  list->SetComputeRootDescriptorTable(kMaskTexture, mask);
  list->SetComputeRootUnorderedAccessView(kMasks, masks);
  list->SetComputeRoot32BitConstants(kConsts, 1, &slot, kMaskSlot);
  list->Dispatch(kMaskGrid * kMaskGrid / 32 / 64, 1, 1);
  return 0xC0000000u | (kMaskGrid - 1) << 21 | (kMaskGrid - 1) << 12 | (slot & 0xFFFu);
}

}  // namespace ff7rt::draws
