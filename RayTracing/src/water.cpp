// SPDX-License-Identifier: MIT

#include "water.hpp"

#include <vector>

#include "compute.hpp"
#include "kWaterReflect.h"
#include "probes.hpp"

namespace ff7rt::water {
namespace {

ID3D12PipelineState* g_pso = nullptr;
ID3D12DescriptorHeap* g_rtv_heap = nullptr;
ID3D12DescriptorHeap* g_srv_heap = nullptr;
UINT g_rtv_inc = 0;
UINT g_srv_inc = 0;

ID3D12Resource* g_gbuf = nullptr;
ID3D12Resource* g_depth = nullptr;
ID3D12Resource* g_reflect = nullptr;
uint32_t g_width = 0;
uint32_t g_height = 0;

// Old resources kept alive until Shutdown (in-flight frames may still reference them after a resize).
std::vector<ID3D12Resource*> g_retired;

ID3D12Resource* MakeTexture2D(ID3D12Device* device, uint32_t w, uint32_t h, DXGI_FORMAT fmt, const wchar_t* name) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = w;
  desc.Height = h;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = fmt;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  D3D12_CLEAR_VALUE clear = {};
  clear.Format = fmt;
  ID3D12Resource* res = nullptr;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, &clear,
                                             IID_PPV_ARGS(&res)))) {
    return nullptr;
  }
  res->SetName(name);
  return res;
}

void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
             D3D12_RESOURCE_STATES after) {
  if (res == nullptr || before == after) return;
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = res;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  list->ResourceBarrier(1, &b);
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  if (device == nullptr) {
    if (error != nullptr) *error = "null device";
    return false;
  }
  D3D12_DESCRIPTOR_HEAP_DESC rtv = {};
  rtv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  rtv.NumDescriptors = 2;
  if (FAILED(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&g_rtv_heap)))) {
    if (error != nullptr) *error = "water RTV descriptor heap failed";
    return false;
  }
  g_rtv_heap->SetName(L"FF7RT water RTV heap");
  g_rtv_inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

  D3D12_DESCRIPTOR_HEAP_DESC srv = {};
  srv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  srv.NumDescriptors = 2;
  srv.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(device->CreateDescriptorHeap(&srv, IID_PPV_ARGS(&g_srv_heap)))) {
    Shutdown();
    if (error != nullptr) *error = "water SRV descriptor heap failed";
    return false;
  }
  g_srv_heap->SetName(L"FF7RT water SRV heap");
  g_srv_inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

  ID3D12RootSignature* root = probes::RootSignature();
  if (root == nullptr) {
    Shutdown();
    if (error != nullptr) *error = "probes root signature not initialized";
    return false;
  }
  g_pso = compute::MakePipeline(device, root, kWaterReflect, sizeof(kWaterReflect), "water reflections", error);
  if (g_pso == nullptr) {
    Shutdown();
    return false;
  }
  return true;
}

void Shutdown() {
  if (g_pso != nullptr) { g_pso->Release(); g_pso = nullptr; }
  if (g_gbuf != nullptr) { g_gbuf->Release(); g_gbuf = nullptr; }
  if (g_depth != nullptr) { g_depth->Release(); g_depth = nullptr; }
  if (g_reflect != nullptr) { g_reflect->Release(); g_reflect = nullptr; }
  for (ID3D12Resource* r : g_retired) r->Release();
  g_retired.clear();
  if (g_rtv_heap != nullptr) { g_rtv_heap->Release(); g_rtv_heap = nullptr; }
  if (g_srv_heap != nullptr) { g_srv_heap->Release(); g_srv_heap = nullptr; }
  g_width = 0;
  g_height = 0;
}

bool ready() { return g_pso != nullptr && g_rtv_heap != nullptr && g_srv_heap != nullptr; }

bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height) {
  if (!ready() || device == nullptr || width == 0 || height == 0) return false;
  if (g_gbuf != nullptr && g_depth != nullptr && g_reflect != nullptr && g_width == width && g_height == height)
    return true;

  ID3D12Resource* gbuf = MakeTexture2D(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, L"FF7RT water Gbuf");
  ID3D12Resource* depth = MakeTexture2D(device, width, height, DXGI_FORMAT_R32_FLOAT, L"FF7RT water Depth");
  const uint64_t bytes = 16ull + uint64_t{width} * height * 8ull;
  ID3D12Resource* reflect = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes,
                                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (gbuf == nullptr || depth == nullptr || reflect == nullptr) {
    if (gbuf != nullptr) gbuf->Release();
    if (depth != nullptr) depth->Release();
    if (reflect != nullptr) reflect->Release();
    return false;
  }
  reflect->SetName(L"FF7RT water Reflect");

  if (g_gbuf != nullptr) g_retired.push_back(g_gbuf);
  if (g_depth != nullptr) g_retired.push_back(g_depth);
  if (g_reflect != nullptr) g_retired.push_back(g_reflect);
  g_gbuf = gbuf;
  g_depth = depth;
  g_reflect = reflect;
  g_width = width;
  g_height = height;

  // RTVs: [0] WaterGbuf, [1] WaterDepth.
  D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
  device->CreateRenderTargetView(g_gbuf, nullptr, rtv);
  rtv.ptr += g_rtv_inc;
  device->CreateRenderTargetView(g_depth, nullptr, rtv);

  // SRVs: [0] WaterDepth (t0), [1] WaterGbuf (t1).
  D3D12_SHADER_RESOURCE_VIEW_DESC srv_d = {};
  srv_d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv_d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv_d.Texture2D.MipLevels = 1;
  D3D12_CPU_DESCRIPTOR_HANDLE srv = g_srv_heap->GetCPUDescriptorHandleForHeapStart();
  srv_d.Format = DXGI_FORMAT_R32_FLOAT;
  device->CreateShaderResourceView(g_depth, &srv_d, srv);
  srv.ptr += g_srv_inc;
  srv_d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  device->CreateShaderResourceView(g_gbuf, &srv_d, srv);
  return true;
}

void BeginGbuf(ID3D12GraphicsCommandList* list) {
  D3D12_RESOURCE_BARRIER b[2] = {};
  b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b[0].Transition.pResource = g_gbuf;
  b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
  b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
  b[1] = b[0];
  b[1].Transition.pResource = g_depth;
  list->ResourceBarrier(2, b);

  // Clear WaterDepth to 0 (non-water pixels skipped in WaterReflectCS).
  const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  D3D12_CPU_DESCRIPTOR_HANDLE depth_rtv = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
  depth_rtv.ptr += g_rtv_inc;
  list->ClearRenderTargetView(depth_rtv, zero, 0, nullptr);
}

void RecordTrace(ID3D12GraphicsCommandList* list, const gi::LightInputs& base_in, bool emissive) {
  if (!ready() || g_gbuf == nullptr || g_depth == nullptr || g_reflect == nullptr) return;

  D3D12_RESOURCE_BARRIER b_in[3] = {};
  b_in[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_in[0].Transition.pResource = g_gbuf;
  b_in[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_in[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
  b_in[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  b_in[1] = b_in[0];
  b_in[1].Transition.pResource = g_depth;
  b_in[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_in[2].Transition.pResource = g_reflect;
  b_in[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_in[2].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
  b_in[2].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  list->ResourceBarrier(3, b_in);

  ID3D12DescriptorHeap* heaps[1] = {g_srv_heap};
  list->SetDescriptorHeaps(1, heaps);

  gi::LightInputs in = base_in;
  D3D12_GPU_DESCRIPTOR_HANDLE srv = g_srv_heap->GetGPUDescriptorHandleForHeapStart();
  in.depth = srv;
  srv.ptr += g_srv_inc;
  in.gbuffer_a = srv;
  in.gbuffer_b = {0};
  in.b = {0};
  in.velocity = {0};
  in.out_pitch = g_width;
  in.rays = (in.rays & ~0xFFFFu) | (emissive ? 0x80u : 0u);

  probes::RecordBegin(list);
  probes::RecordWithProbes(list, in, g_pso, g_reflect->GetGPUVirtualAddress(), 0, (in.width + 7) / 8,
                           (in.height + 7) / 8);
  probes::RecordEnd(list);

  D3D12_RESOURCE_BARRIER b_out[3] = {};
  b_out[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_out[0].Transition.pResource = g_reflect;
  b_out[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_out[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  b_out[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  b_out[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_out[1].Transition.pResource = g_gbuf;
  b_out[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_out[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  b_out[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
  b_out[2] = b_out[1];
  b_out[2].Transition.pResource = g_depth;
  list->ResourceBarrier(3, b_out);
}

void EndShade(ID3D12GraphicsCommandList* list) {
  Barrier(list, g_reflect, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
}

D3D12_CPU_DESCRIPTOR_HANDLE RtvStart() { return g_rtv_heap->GetCPUDescriptorHandleForHeapStart(); }
D3D12_GPU_VIRTUAL_ADDRESS ReflectVa() { return g_reflect != nullptr ? g_reflect->GetGPUVirtualAddress() : 0; }
uint32_t Width() { return g_width; }
uint32_t Height() { return g_height; }

}  // namespace ff7rt::water
