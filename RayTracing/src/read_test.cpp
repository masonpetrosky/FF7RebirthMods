// SPDX-License-Identifier: MIT

#include "read_test.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "kReadTestClear.h"
#include "kReadTestMain.h"

namespace ff7rt::read_test {
namespace {

constexpr uint32_t kSlots = 8;
constexpr uint32_t kResultBytes = 256;

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_clear = nullptr;
ID3D12PipelineState* g_main = nullptr;
ID3D12Resource* g_output = nullptr;    // default heap, UNORDERED_ACCESS between uses
ID3D12Resource* g_readback = nullptr;  // kSlots results
std::atomic<uint64_t> g_recorded[kSlots];

ID3D12Resource* Buffer(ID3D12Device* device, D3D12_HEAP_TYPE heap_type, uint64_t size, D3D12_RESOURCE_FLAGS flags,
                       D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = heap_type;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = size;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
  ID3D12Resource* resource = nullptr;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                             IID_PPV_ARGS(&resource))))
    return nullptr;
  return resource;
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = resource;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  return b;
}

float FromSortable(uint32_t s) {
  const uint32_t u = (s & 0x80000000u) != 0 ? (s & 0x7FFFFFFFu) : ~s;
  float f;
  memcpy(&f, &u, sizeof(f));
  return f;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  // One table per array, each an unbounded SRV range at the game's register (descriptors and data volatile: they
  // are the game's, written per dispatch), the game's three root constant buffers and our output as a root UAV.
  D3D12_DESCRIPTOR_RANGE1 ranges[5] = {};
  const struct {
    UINT count, space;
  } arrays[5] = {{3, 0}, {UINT_MAX, 1}, {UINT_MAX, 3}, {UINT_MAX, 4}, {UINT_MAX, 6}};
  D3D12_ROOT_PARAMETER1 params[9] = {};
  for (int i = 0; i < 5; ++i) {
    ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[i].NumDescriptors = arrays[i].count;
    ranges[i].BaseShaderRegister = 0;
    ranges[i].RegisterSpace = arrays[i].space;
    ranges[i].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    ranges[i].OffsetInDescriptorsFromTableStart = 0;
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[i].DescriptorTable.NumDescriptorRanges = 1;
    params[i].DescriptorTable.pDescriptorRanges = &ranges[i];
    params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  for (int i = 0; i < 3; ++i) {
    params[5 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[5 + i].Descriptor.ShaderRegister = static_cast<UINT>(i);
    params[5 + i].Descriptor.RegisterSpace = 0;
    params[5 + i].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    params[5 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  params[8].Descriptor.ShaderRegister = 0;
  params[8].Descriptor.RegisterSpace = 99;
  params[8].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = 9;
  desc.Desc_1_1.pParameters = params;
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "root signature";
    if (message != nullptr) message->Release();
    return false;
  }
  const HRESULT hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_root));
  blob->Release();
  if (FAILED(hr)) {
    *error = "CreateRootSignature failed";
    return false;
  }
  D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = g_root;
  pso.CS = {kReadTestClear, sizeof(kReadTestClear)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_clear)))) {
    *error = "the clear pipeline failed";
    return false;
  }
  pso.CS = {kReadTestMain, sizeof(kReadTestMain)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_main)))) {
    *error = "the main pipeline failed";
    return false;
  }
  g_output = Buffer(device, D3D12_HEAP_TYPE_DEFAULT, kResultBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  g_readback = Buffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kResultBytes} * kSlots, D3D12_RESOURCE_FLAG_NONE,
                      D3D12_RESOURCE_STATE_COPY_DEST);
  if (g_output == nullptr || g_readback == nullptr) {
    *error = "buffers";
    return false;
  }
  return true;
}

bool ready() { return g_main != nullptr && g_output != nullptr && g_readback != nullptr; }

void Record(ID3D12GraphicsCommandList* list, const Inputs& in, uint64_t window) {
  const uint32_t slot = static_cast<uint32_t>(window % kSlots);
  list->SetComputeRootSignature(g_root);
  const uint64_t tables[5] = {in.space0, in.control_points, in.meshlets, in.unique_vertex_indices, in.positions};
  for (UINT i = 0; i < 5; ++i) list->SetComputeRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{tables[i]});
  list->SetComputeRootConstantBufferView(5, in.globals);
  list->SetComputeRootConstantBufferView(6, in.view);
  list->SetComputeRootConstantBufferView(7, in.groups);
  list->SetComputeRootUnorderedAccessView(8, g_output->GetGPUVirtualAddress());
  list->SetPipelineState(g_clear);
  list->Dispatch(1, 1, 1);
  D3D12_RESOURCE_BARRIER uav = {};
  uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  uav.UAV.pResource = g_output;
  list->ResourceBarrier(1, &uav);
  list->SetPipelineState(g_main);
  list->Dispatch(256, 1, 1);
  D3D12_RESOURCE_BARRIER to_copy =
      Transition(g_output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->ResourceBarrier(1, &to_copy);
  list->CopyBufferRegion(g_readback, uint64_t{slot} * kResultBytes, g_output, 0, kResultBytes);
  D3D12_RESOURCE_BARRIER back =
      Transition(g_output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->ResourceBarrier(1, &back);
  g_recorded[slot] = window;
}

bool ReadWords(uint64_t window, uint32_t words[64]) {
  const uint32_t slot = static_cast<uint32_t>(window % kSlots);
  if (g_readback == nullptr || g_recorded[slot] != window) return false;
  const D3D12_RANGE range = {uint64_t{slot} * kResultBytes, uint64_t{slot + 1} * kResultBytes};
  void* data = nullptr;
  if (FAILED(g_readback->Map(0, &range, &data))) return false;
  memcpy(words, static_cast<const uint8_t*>(data) + range.Begin, kResultBytes);
  const D3D12_RANGE nothing = {0, 0};
  g_readback->Unmap(0, &nothing);
  return true;
}

std::string Read(uint64_t window) {
  uint32_t w[kResultBytes / 4];
  if (!ReadWords(window, w)) return "no read test recorded";
  float camera[3];
  memcpy(camera, &w[10], sizeof(camera));
  char text[512];
  if (w[0] == 0) {
    snprintf(text, sizeof(text),
             "read test: no meshlet (dispatch list %u, counts %d %d, skipped %u, camera %.0f %.0f %.0f)", w[2],
             static_cast<int>(w[13]), static_cast<int>(w[14]), w[3], camera[0], camera[1], camera[2]);
    return text;
  }
  const float lo[3] = {FromSortable(w[4]), FromSortable(w[5]), FromSortable(w[6])};
  const float hi[3] = {FromSortable(w[7]), FromSortable(w[8]), FromSortable(w[9])};
  snprintf(text, sizeof(text),
           "read test: %u meshlets of the dispatch's %u, %u vertices, groups %u-%u (counts %d %d), skipped %u; world "
           "box %.0f..%.0f, %.0f..%.0f, %.0f..%.0f cm; camera %.0f %.0f %.0f",
           w[0], w[2], w[1], w[15], w[16], static_cast<int>(w[13]), static_cast<int>(w[14]), w[3], lo[0], hi[0], lo[1],
           hi[1], lo[2], hi[2], camera[0], camera[1], camera[2]);
  return text;
}

void Shutdown() {
  for (IUnknown* p : {static_cast<IUnknown*>(g_main), static_cast<IUnknown*>(g_clear), static_cast<IUnknown*>(g_root),
                      static_cast<IUnknown*>(g_output), static_cast<IUnknown*>(g_readback)})
    if (p != nullptr) p->Release();
  g_main = g_clear = nullptr;
  g_root = nullptr;
  g_output = g_readback = nullptr;
}

}  // namespace ff7rt::read_test
