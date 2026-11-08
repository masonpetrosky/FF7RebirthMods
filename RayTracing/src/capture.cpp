// SPDX-License-Identifier: MIT

#include "capture.hpp"

#include <algorithm>

#include "kCaptureClearCounters.h"
#include "kCaptureCut.h"
#include "kCaptureDecode.h"
#include "kCaptureDecodeClear.h"
#include "kCaptureSize.h"

namespace ff7rt::capture {
namespace {

ID3D12RootSignature* g_cut_root = nullptr;
ID3D12PipelineState* g_clear = nullptr;
ID3D12PipelineState* g_cut = nullptr;
ID3D12RootSignature* g_decode_root = nullptr;
ID3D12PipelineState* g_decode_clear = nullptr;
ID3D12PipelineState* g_size = nullptr;
ID3D12PipelineState* g_decode = nullptr;

// Root SRVs t0.. (read-only copies), root UAVs u0.., then eight root constants at b0.
constexpr UINT kConstants = 8;

ID3D12RootSignature* MakeRoot(ID3D12Device* device, UINT srvs, UINT uavs, const char* name, std::string* error) {
  D3D12_ROOT_PARAMETER1 params[16] = {};
  UINT n = 0;
  for (UINT i = 0; i < srvs; ++i, ++n) {
    params[n].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[n].Descriptor.ShaderRegister = i;
    params[n].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
    params[n].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  for (UINT i = 0; i < uavs; ++i, ++n) {
    params[n].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[n].Descriptor.ShaderRegister = i;
    params[n].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    params[n].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  params[n].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[n].Constants.ShaderRegister = 0;
  params[n].Constants.Num32BitValues = kConstants;
  params[n].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  ++n;
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = n;
  desc.Desc_1_1.pParameters = params;
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = std::string(name) + " root signature: " +
             (message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "serialize failed");
    if (message != nullptr) message->Release();
    return nullptr;
  }
  ID3D12RootSignature* root = nullptr;
  const HRESULT hr =
      device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
  blob->Release();
  if (FAILED(hr)) *error = std::string("CreateRootSignature (") + name + ") failed";
  return root;
}

ID3D12PipelineState* MakePipeline(ID3D12Device* device, ID3D12RootSignature* root, const void* code, size_t size,
                                  const char* name, std::string* error) {
  D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = root;
  pso.CS = {code, size};
  ID3D12PipelineState* pipeline = nullptr;
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline))))
    *error = std::string("the ") + name + " pipeline failed";
  return pipeline;
}

void UavBarrier(ID3D12GraphicsCommandList* list) {
  D3D12_RESOURCE_BARRIER uav = {};
  uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;  // all UAV accesses
  list->ResourceBarrier(1, &uav);
}

// Binds the decode root signature's arguments. Size does not read mesh_base or write the soup; those slots get
// another valid address of the same call when they are not set yet.
void BindDecode(ID3D12GraphicsCommandList* list, const DecodeInputs& in, const DecodeOutputs& out, uint32_t groups_x) {
  list->SetComputeRootSignature(g_decode_root);
  const D3D12_GPU_VIRTUAL_ADDRESS srvs[7] = {in.meshlets, in.unique_vertex_indices, in.primitive_indices, in.positions,
                                             in.entries,  in.runs, in.mesh_base != 0 ? in.mesh_base : in.runs};
  for (UINT i = 0; i < 7; ++i) list->SetComputeRootShaderResourceView(i, srvs[i]);
  list->SetComputeRootUnorderedAccessView(7, out.mesh_triangles);
  list->SetComputeRootUnorderedAccessView(8, out.entry_offsets);
  list->SetComputeRootUnorderedAccessView(9, out.soup != 0 ? out.soup : out.mesh_triangles);
  list->SetComputeRootUnorderedAccessView(10, out.counters);
  const uint32_t constants[kConstants] = {in.entry_count,  in.meshlet_count, in.uvi_count,        in.prim_count,
                                          in.vertex_count, in.mesh_count,    out.soup_triangles, groups_x};
  list->SetComputeRoot32BitConstants(11, kConstants, constants, 0);
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  g_cut_root = MakeRoot(device, 6, 3, "cut", error);
  g_decode_root = g_cut_root != nullptr ? MakeRoot(device, 7, 4, "decode", error) : nullptr;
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

bool ready() { return g_cut != nullptr && g_decode != nullptr; }

void RecordCut(ID3D12GraphicsCommandList* list, const CutInputs& in, const CutOutputs& out) {
  list->SetComputeRootSignature(g_cut_root);
  const D3D12_GPU_VIRTUAL_ADDRESS srvs[6] = {in.mesh_infos, in.current_mips, in.nodes,
                                             in.lod_groups, in.group_indices, in.cull_data};
  for (UINT i = 0; i < 6; ++i) list->SetComputeRootShaderResourceView(i, srvs[i]);
  list->SetComputeRootUnorderedAccessView(6, out.meshes);
  list->SetComputeRootUnorderedAccessView(7, out.meshlets);
  list->SetComputeRootUnorderedAccessView(8, out.counters);
  const uint32_t constants[kConstants] = {in.mesh_count,  in.mip_count,     in.node_count, in.lod_group_count,
                                          in.index_count, in.meshlet_count, out.capacity,  0};
  list->SetComputeRoot32BitConstants(9, kConstants, constants, 0);
  list->SetPipelineState(g_clear);
  list->Dispatch(1, 1, 1);
  UavBarrier(list);  // the counters were just cleared
  list->SetPipelineState(g_cut);
  list->Dispatch((in.mesh_count + 63) / 64, 1, 1);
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
  for (IUnknown* p : {static_cast<IUnknown*>(g_decode), static_cast<IUnknown*>(g_size),
                      static_cast<IUnknown*>(g_decode_clear), static_cast<IUnknown*>(g_decode_root),
                      static_cast<IUnknown*>(g_cut), static_cast<IUnknown*>(g_clear), static_cast<IUnknown*>(g_cut_root)})
    if (p != nullptr) p->Release();
  g_decode = g_size = g_decode_clear = g_cut = g_clear = nullptr;
  g_decode_root = g_cut_root = nullptr;
}

}  // namespace ff7rt::capture
