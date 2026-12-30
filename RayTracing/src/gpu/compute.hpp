// Plumbing shared by our native Direct3D 12 passes: buffers, root signatures and their parameters, pipelines,
// barriers.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ff7rt::compute {

// A committed buffer of at least 256 bytes. Null on failure.
ID3D12Resource* MakeBuffer(ID3D12Device* device, D3D12_HEAP_TYPE type, uint64_t bytes, D3D12_RESOURCE_FLAGS flags,
                           D3D12_RESOURCE_STATES state);

// A committed 2D texture of one mip that compute shaders write. Null on failure.
ID3D12Resource* MakeTexture(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                            D3D12_RESOURCE_STATES state, const wchar_t* name);

// What another size replaced, let go once no frame in flight can read it. The caller counts (its pictures).
class Retired {
 public:
  void Take(ID3D12Resource** resource, uint64_t now);  // *resource is null after it; null is fine
  void Release(uint64_t now, uint64_t after);          // those taken `after` counts ago or longer
  void Clear();                                        // all of them

 private:
  struct One {
    ID3D12Resource* resource;
    uint64_t at;
  };
  std::vector<One> all_;
};

// Root parameters, visible to every stage unless given: a root CBV, SRV or UAV; 32-bit constants; a descriptor table
// of one range (which must outlive MakeRootSignature).
D3D12_ROOT_PARAMETER1 RootView(D3D12_ROOT_PARAMETER_TYPE type, UINT reg, UINT space = 0,
                               D3D12_ROOT_DESCRIPTOR_FLAGS flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE,
                               D3D12_SHADER_VISIBILITY visibility = D3D12_SHADER_VISIBILITY_ALL);
D3D12_ROOT_PARAMETER1 RootConstants(UINT reg, UINT space, UINT count,
                                    D3D12_SHADER_VISIBILITY visibility = D3D12_SHADER_VISIBILITY_ALL);
D3D12_ROOT_PARAMETER1 RootTable(const D3D12_DESCRIPTOR_RANGE1* range,
                                D3D12_SHADER_VISIBILITY visibility = D3D12_SHADER_VISIBILITY_ALL);

// A version 1.1 root signature of `params` (and one static sampler, when given). Null, with why in *error, on
// failure; `name` says whose.
ID3D12RootSignature* MakeRootSignature(ID3D12Device* device, const std::vector<D3D12_ROOT_PARAMETER1>& params,
                                       const char* name, std::string* error,
                                       D3D12_ROOT_SIGNATURE_FLAGS flags = D3D12_ROOT_SIGNATURE_FLAG_NONE,
                                       const D3D12_STATIC_SAMPLER_DESC* sampler = nullptr);

// A root signature of `srvs` root SRVs (t0.., data static while set), `uavs` root UAVs (u0.., volatile) and
// `constants` 32-bit root constants at b0, in that parameter order. Null (and *error set) on failure.
ID3D12RootSignature* MakeRoot(ID3D12Device* device, UINT srvs, UINT uavs, UINT constants, const char* name,
                              std::string* error);

ID3D12PipelineState* MakePipeline(ID3D12Device* device, ID3D12RootSignature* root, const void* code, size_t size,
                                  const char* name, std::string* error);

// Each target starts empty. Publish all pipelines together after the helpers join or release the entire batch.
struct Pipeline {
  ID3D12PipelineState*& target;
  std::span<const unsigned char> code;
  const char* name;
};
bool MakePipelines(ID3D12Device* device, ID3D12RootSignature* root, std::span<const Pipeline> jobs, std::string* error);

// A barrier on all unordered accesses.
void UavBarrier(ID3D12GraphicsCommandList* list);

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after);

inline void Release(IUnknown* p) {
  if (p != nullptr) p->Release();
}

}  // namespace ff7rt::compute
