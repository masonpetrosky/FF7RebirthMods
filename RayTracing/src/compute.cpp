// SPDX-License-Identifier: MIT

#include "compute.hpp"

namespace ff7rt::compute {

ID3D12RootSignature* MakeRoot(ID3D12Device* device, UINT srvs, UINT uavs, UINT constants, const char* name,
                              std::string* error) {
  D3D12_ROOT_PARAMETER1 params[24] = {};
  if (srvs + uavs + 1 > 24) {
    *error = std::string(name) + " root signature: too many parameters";
    return nullptr;
  }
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
  if (constants != 0) {
    params[n].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[n].Constants.ShaderRegister = 0;
    params[n].Constants.Num32BitValues = constants;
    params[n].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    ++n;
  }
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = n;
  desc.Desc_1_1.pParameters = params;
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = std::string(name) + " root signature: " +
             (message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "serialize failed");
    Release(message);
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
  if (root == nullptr) return nullptr;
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
  uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  list->ResourceBarrier(1, &uav);
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = resource;
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = before;
  barrier.Transition.StateAfter = after;
  list->ResourceBarrier(1, &barrier);
}

}  // namespace ff7rt::compute
