// SPDX-License-Identifier: MIT

#include "capture.hpp"

#include "kCaptureClearCounters.h"
#include "kCaptureCut.h"

namespace ff7rt::capture {
namespace {

ID3D12RootSignature* g_cut_root = nullptr;
ID3D12PipelineState* g_clear = nullptr;
ID3D12PipelineState* g_cut = nullptr;

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  // t0-t5 root SRVs (raw copies), u0-u2 root UAVs, b0 eight root constants (sizes).
  D3D12_ROOT_PARAMETER1 params[10] = {};
  for (UINT i = 0; i < 6; ++i) {
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[i].Descriptor.ShaderRegister = i;
    params[i].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
    params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  for (UINT i = 0; i < 3; ++i) {
    params[6 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[6 + i].Descriptor.ShaderRegister = i;
    params[6 + i].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    params[6 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[9].Constants.ShaderRegister = 0;
  params[9].Constants.Num32BitValues = 8;
  params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = 10;
  desc.Desc_1_1.pParameters = params;
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "cut root signature";
    if (message != nullptr) message->Release();
    return false;
  }
  const HRESULT hr =
      device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_cut_root));
  blob->Release();
  if (FAILED(hr)) {
    *error = "CreateRootSignature (cut) failed";
    return false;
  }
  D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = g_cut_root;
  pso.CS = {kCaptureClearCounters, sizeof(kCaptureClearCounters)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_clear)))) {
    *error = "the counter clear pipeline failed";
    return false;
  }
  pso.CS = {kCaptureCut, sizeof(kCaptureCut)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_cut)))) {
    *error = "the cut pipeline failed";
    return false;
  }
  return true;
}

bool ready() { return g_cut != nullptr; }

void RecordCut(ID3D12GraphicsCommandList* list, const CutInputs& in, const CutOutputs& out) {
  list->SetComputeRootSignature(g_cut_root);
  const D3D12_GPU_VIRTUAL_ADDRESS srvs[6] = {in.mesh_infos, in.current_mips, in.nodes,
                                             in.lod_groups, in.group_indices, in.cull_data};
  for (UINT i = 0; i < 6; ++i) list->SetComputeRootShaderResourceView(i, srvs[i]);
  list->SetComputeRootUnorderedAccessView(6, out.meshes);
  list->SetComputeRootUnorderedAccessView(7, out.meshlets);
  list->SetComputeRootUnorderedAccessView(8, out.counters);
  const uint32_t constants[8] = {in.mesh_count,  in.mip_count,     in.node_count, in.lod_group_count,
                                 in.index_count, in.meshlet_count, out.capacity,  0};
  list->SetComputeRoot32BitConstants(9, 8, constants, 0);
  list->SetPipelineState(g_clear);
  list->Dispatch(1, 1, 1);
  D3D12_RESOURCE_BARRIER uav = {};
  uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;  // all UAV accesses: the counters were just cleared
  list->ResourceBarrier(1, &uav);
  list->SetPipelineState(g_cut);
  list->Dispatch((in.mesh_count + 63) / 64, 1, 1);
}

void Shutdown() {
  for (IUnknown* p : {static_cast<IUnknown*>(g_cut), static_cast<IUnknown*>(g_clear), static_cast<IUnknown*>(g_cut_root)})
    if (p != nullptr) p->Release();
  g_cut = g_clear = nullptr;
  g_cut_root = nullptr;
}

}  // namespace ff7rt::capture
