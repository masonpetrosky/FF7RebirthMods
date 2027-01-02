// SPDX-License-Identifier: MIT

#include "capture/capture.hpp"

#include <algorithm>

#include "gpu/compute.hpp"
#include "kCaptureClearCounters.h"
#include "kCaptureCut.h"
#include "kCaptureDecode.h"
#include "kCaptureDecodeClear.h"
#include "kCaptureSize.h"

namespace ff7rt::capture {
namespace {

using compute::MakePipeline;
using compute::UavBarrier;

ID3D12RootSignature* g_cut_root = nullptr;
ID3D12PipelineState* g_clear = nullptr;
ID3D12PipelineState* g_cut = nullptr;
ID3D12RootSignature* g_decode_root = nullptr;
ID3D12PipelineState* g_decode_clear = nullptr;
ID3D12PipelineState* g_size = nullptr;
ID3D12PipelineState* g_decode = nullptr;

// Root constants at b0: the cut's eight, the decode's nine.
constexpr UINT kConstants = 10, kDecodeConstants = 9;

// Binds the decode root signature's arguments. Size does not read mesh_base or write the soup; those slots get
// another valid address of the same call when they are not set yet.
void BindDecode(ID3D12GraphicsCommandList* list, const DecodeInputs& in, const DecodeOutputs& out, uint32_t groups_x) {
  list->SetComputeRootSignature(g_decode_root);
  const D3D12_GPU_VIRTUAL_ADDRESS srvs[8] = {in.meshlets,
                                             in.unique_vertex_indices,
                                             in.primitive_indices,
                                             in.positions,
                                             in.entries,
                                             in.runs,
                                             in.mesh_base != 0 ? in.mesh_base : in.runs,
                                             in.cull_data != 0 ? in.cull_data : in.runs};
  for (UINT i = 0; i < 8; ++i) list->SetComputeRootShaderResourceView(i, srvs[i]);
  list->SetComputeRootUnorderedAccessView(8, out.mesh_triangles);
  list->SetComputeRootUnorderedAccessView(9, out.entry_offsets);
  list->SetComputeRootUnorderedAccessView(10, out.soup != 0 ? out.soup : out.mesh_triangles);
  list->SetComputeRootUnorderedAccessView(11, out.counters);
  const uint32_t cull_count = in.cull_data != 0 ? in.cull_count : 0;
  const uint32_t constants[kDecodeConstants] = {in.entry_count,     in.meshlet_count, in.uvi_count,
                                                in.prim_count,      in.vertex_count,  in.mesh_count,
                                                out.soup_triangles, groups_x,         cull_count};
  list->SetComputeRoot32BitConstants(12, kDecodeConstants, constants, 0);
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  g_cut_root = compute::MakeRoot(device, 7, 3, kConstants, "cut", error);
  g_decode_root = g_cut_root != nullptr ? compute::MakeRoot(device, 8, 4, kDecodeConstants, "decode", error) : nullptr;
  if (g_decode_root == nullptr) return false;
  g_clear = MakePipeline(device, g_cut_root, kCaptureClearCounters, sizeof(kCaptureClearCounters), "cut clear", error);
  g_cut = MakePipeline(device, g_cut_root, kCaptureCut, sizeof(kCaptureCut), "cut", error);
  g_decode_clear =
      MakePipeline(device, g_decode_root, kCaptureDecodeClear, sizeof(kCaptureDecodeClear), "decode clear", error);
  g_size = MakePipeline(device, g_decode_root, kCaptureSize, sizeof(kCaptureSize), "size", error);
  g_decode = MakePipeline(device, g_decode_root, kCaptureDecode, sizeof(kCaptureDecode), "decode", error);
  return g_clear != nullptr && g_cut != nullptr && g_decode_clear != nullptr && g_size != nullptr &&
         g_decode != nullptr;
}

bool ready() {
  return g_cut != nullptr && g_decode != nullptr;
}

void RecordCut(ID3D12GraphicsCommandList* list, const CutInputs& in, const CutOutputs& out) {
  list->SetComputeRootSignature(g_cut_root);
  const uint32_t prefab_count = in.primitive_infos != 0 ? in.prefab_count : 0;
  const D3D12_GPU_VIRTUAL_ADDRESS srvs[7] = {in.mesh_infos,
                                             in.current_mips,
                                             in.nodes,
                                             in.lod_groups,
                                             in.group_indices,
                                             in.cull_data,
                                             prefab_count != 0 ? in.primitive_infos : in.mesh_infos};
  for (UINT i = 0; i < 7; ++i) list->SetComputeRootShaderResourceView(i, srvs[i]);
  list->SetComputeRootUnorderedAccessView(7, out.meshes);
  list->SetComputeRootUnorderedAccessView(8, out.meshlets);
  list->SetComputeRootUnorderedAccessView(9, out.counters);
  const uint32_t constants[kConstants] = {in.mesh_count,  in.mip_count,     in.node_count, in.lod_group_count,
                                          in.index_count, in.meshlet_count, out.capacity,  out.marker,
                                          prefab_count,   in.detail_mesh};
  list->SetComputeRoot32BitConstants(10, kConstants, constants, 0);
  list->SetPipelineState(g_clear);
  list->Dispatch(1, 1, 1);
  UavBarrier(list);  // the counters were just cleared
  list->SetPipelineState(g_cut);
  list->Dispatch((in.Runs() + 63) / 64, 1, 1);
}

void RecordSize(ID3D12GraphicsCommandList* list, const DecodeInputs& in, const DecodeOutputs& out) {
  BindDecode(list, in, out, 0);
  list->SetPipelineState(g_decode_clear);
  list->Dispatch(1, 1, 1);
  UavBarrier(list);  // the counters were just cleared
  list->SetPipelineState(g_size);
  list->Dispatch((in.mesh_count + 63) / 64, 1, 1);
}

void RecordDecode(ID3D12GraphicsCommandList* list, const DecodeInputs& in, const DecodeOutputs& out) {
  if (in.entry_count == 0) return;
  const uint32_t groups_x = std::min<uint32_t>(in.entry_count, 65535);
  BindDecode(list, in, out, groups_x);
  list->SetPipelineState(g_decode);
  list->Dispatch(groups_x, (in.entry_count + groups_x - 1) / groups_x, 1);
}

void Shutdown() {
  for (IUnknown* p :
       {static_cast<IUnknown*>(g_decode), static_cast<IUnknown*>(g_size), static_cast<IUnknown*>(g_decode_clear),
        static_cast<IUnknown*>(g_decode_root), static_cast<IUnknown*>(g_cut), static_cast<IUnknown*>(g_clear),
        static_cast<IUnknown*>(g_cut_root)})
    if (p != nullptr) p->Release();
  g_decode = g_size = g_decode_clear = g_cut = g_clear = nullptr;
  g_decode_root = g_cut_root = nullptr;
}

}  // namespace ff7rt::capture
