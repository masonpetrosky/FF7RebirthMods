// SPDX-License-Identifier: MIT

#include "gpu/compute.hpp"

#include <algorithm>
#include <atomic>
#include <system_error>
#include <thread>

namespace ff7rt::compute {

ID3D12Resource* MakeBuffer(ID3D12Device* device, D3D12_HEAP_TYPE type, uint64_t bytes, D3D12_RESOURCE_FLAGS flags,
                           D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = type;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = bytes < 256 ? 256 : bytes;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
  ID3D12Resource* r = nullptr;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r))))
    return nullptr;
  return r;
}

ID3D12Resource* MakeTexture(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                            D3D12_RESOURCE_STATES state, const wchar_t* name) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ID3D12Resource* r = nullptr;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r))))
    return nullptr;
  r->SetName(name);
  return r;
}

void Retired::Take(ID3D12Resource** resource, uint64_t now) {
  if (*resource != nullptr) all_.push_back({*resource, now});
  *resource = nullptr;
}

void Retired::Release(uint64_t now, uint64_t after) {
  size_t still = 0;
  for (const One& one : all_) {
    if (now - one.at >= after) one.resource->Release();
    else all_[still++] = one;
  }
  all_.resize(still);
}

void Retired::Clear() {
  for (const One& one : all_) one.resource->Release();
  all_.clear();
}

D3D12_ROOT_PARAMETER1 RootView(D3D12_ROOT_PARAMETER_TYPE type, UINT reg, UINT space, D3D12_ROOT_DESCRIPTOR_FLAGS flags,
                               D3D12_SHADER_VISIBILITY visibility) {
  D3D12_ROOT_PARAMETER1 p = {};
  p.ParameterType = type;
  p.Descriptor.ShaderRegister = reg;
  p.Descriptor.RegisterSpace = space;
  p.Descriptor.Flags = flags;
  p.ShaderVisibility = visibility;
  return p;
}

D3D12_ROOT_PARAMETER1 RootConstants(UINT reg, UINT space, UINT count, D3D12_SHADER_VISIBILITY visibility) {
  D3D12_ROOT_PARAMETER1 p = {};
  p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  p.Constants.ShaderRegister = reg;
  p.Constants.RegisterSpace = space;
  p.Constants.Num32BitValues = count;
  p.ShaderVisibility = visibility;
  return p;
}

D3D12_ROOT_PARAMETER1 RootTable(const D3D12_DESCRIPTOR_RANGE1* range, D3D12_SHADER_VISIBILITY visibility) {
  D3D12_ROOT_PARAMETER1 p = {};
  p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  p.DescriptorTable.NumDescriptorRanges = 1;
  p.DescriptorTable.pDescriptorRanges = range;
  p.ShaderVisibility = visibility;
  return p;
}

ID3D12RootSignature* MakeRootSignature(ID3D12Device* device, const std::vector<D3D12_ROOT_PARAMETER1>& params,
                                       const char* name, std::string* error, D3D12_ROOT_SIGNATURE_FLAGS flags,
                                       const D3D12_STATIC_SAMPLER_DESC* sampler) {
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = static_cast<UINT>(params.size());
  desc.Desc_1_1.pParameters = params.data();
  desc.Desc_1_1.NumStaticSamplers = sampler != nullptr ? 1 : 0;
  desc.Desc_1_1.pStaticSamplers = sampler;
  desc.Desc_1_1.Flags = flags;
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

ID3D12RootSignature* MakeRoot(ID3D12Device* device, UINT srvs, UINT uavs, UINT constants, const char* name,
                              std::string* error) {
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < srvs; ++i)
    params.push_back(
        RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE));
  for (UINT i = 0; i < uavs; ++i) params.push_back(RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, i));
  if (constants != 0) params.push_back(RootConstants(0, 0, constants));
  return MakeRootSignature(device, params, name, error);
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

// Creation only depends on the root signature and embedded bytecode. Use the startup thread
// and at most three helpers. No command lists or GPU submissions.
bool MakePipelines(ID3D12Device* device, ID3D12RootSignature* root, std::span<const Pipeline> jobs,
                   std::string* error) {
  struct Result {
    ID3D12PipelineState* pipeline = nullptr;
    std::string why;
  };
  std::vector<Result> results(jobs.size());
  std::atomic<size_t> next{0};
  const auto work = [&] {
    for (;;) {
      const size_t i = next.fetch_add(1, std::memory_order_relaxed);
      if (i >= jobs.size()) break;
      const auto& j = jobs[i];
      results[i].pipeline = MakePipeline(device, root, j.code.data(), j.code.size_bytes(), j.name, &results[i].why);
    }
  };
  {
    std::jthread helpers[3];
    const unsigned lanes = std::min(4u, std::thread::hardware_concurrency() / 2);
    for (unsigned i = 1; i < lanes && i < jobs.size(); ++i) {
      try {
        helpers[i - 1] = std::jthread(work);
      } catch (const std::system_error&) {
        break;  // The caller can finish the queue alone.
      }
    }
    work();
  }  // Join before reading results or releasing the root signature.
  for (const auto& result : results) {
    if (!result.pipeline) {
      for (const auto& made : results) Release(made.pipeline);
      if (error) *error = result.why;
      return false;
    }
  }
  for (size_t i = 0; i < jobs.size(); ++i) jobs[i].target = results[i].pipeline;
  return true;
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
