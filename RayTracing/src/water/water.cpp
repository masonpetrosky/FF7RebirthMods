// SPDX-License-Identifier: MIT

#include "water/water.hpp"

#include <algorithm>
#include <mutex>
#include <vector>

#include "gpu/compute.hpp"
#include "indirect/probes.hpp"
#include "kWaterLearn.h"
#include "kWaterReflect.h"

namespace ff7rt::water {
namespace {

constexpr uint32_t kDescSlots = 16;  // ring of descriptor pairs so resizes never overwrite in-flight GPU descriptors
constexpr uint64_t kRetireTicks = 32;
constexpr uint32_t kMaxDimW = 7680, kMaxDimH = 4320;

std::mutex g_mutex;
ID3D12PipelineState* g_pso = nullptr;
ID3D12PipelineState* g_learn = nullptr;
uint64_t g_last_water = 0;
ID3D12DescriptorHeap* g_rtv_heap = nullptr;
ID3D12DescriptorHeap* g_srv_heap = nullptr;
UINT g_rtv_inc = 0;
UINT g_srv_inc = 0;
uint32_t g_desc_slot = kDescSlots - 1;

Target g_target;
uint64_t g_tick = 0;

struct Retired {
  ID3D12Resource* res;
  uint64_t tick;
};
std::vector<Retired> g_retired;

void DrainRetiredLocked() {
  size_t keep = 0;
  for (size_t i = 0; i < g_retired.size(); ++i) {
    if (g_tick - g_retired[i].tick >= kRetireTicks) g_retired[i].res->Release();
    else g_retired[keep++] = g_retired[i];
  }
  g_retired.resize(keep);
}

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
  rtv.NumDescriptors = kDescSlots * 2;
  if (FAILED(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&g_rtv_heap)))) {
    if (error != nullptr) *error = "water RTV descriptor heap failed";
    return false;
  }
  g_rtv_heap->SetName(L"FF7RT water RTV heap");
  g_rtv_inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

  D3D12_DESCRIPTOR_HEAP_DESC srv = {};
  srv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  srv.NumDescriptors = kDescSlots * 2;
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
  if (g_pso != nullptr)
    g_learn = compute::MakePipeline(device, root, kWaterLearn, sizeof(kWaterLearn), "water materials", error);
  if (g_learn == nullptr) {
    Shutdown();
    return false;
  }
  return true;
}

void Tick() {
  std::lock_guard lock(g_mutex);
  ++g_tick;
  if (!g_retired.empty()) DrainRetiredLocked();
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  if (g_pso != nullptr) {
    g_pso->Release();
    g_pso = nullptr;
  }
  if (g_learn != nullptr) g_learn->Release();
  g_learn = nullptr;
  g_last_water = 0;
  if (g_target.materials != nullptr) g_target.materials->Release();
  if (g_target.gbuf != nullptr) g_target.gbuf->Release();
  if (g_target.depth != nullptr) g_target.depth->Release();
  if (g_target.reflect != nullptr) g_target.reflect->Release();
  g_target = {};
  for (const Retired& r : g_retired) r.res->Release();
  g_retired.clear();
  if (g_rtv_heap != nullptr) {
    g_rtv_heap->Release();
    g_rtv_heap = nullptr;
  }
  if (g_srv_heap != nullptr) {
    g_srv_heap->Release();
    g_srv_heap = nullptr;
  }
  g_desc_slot = kDescSlots - 1;
  g_tick = 0;
}

bool ready() {
  std::lock_guard lock(g_mutex);
  return g_pso != nullptr && g_rtv_heap != nullptr && g_srv_heap != nullptr;
}

bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height, Target* out) {
  std::lock_guard lock(g_mutex);
  if (g_pso == nullptr || g_rtv_heap == nullptr || g_srv_heap == nullptr || device == nullptr || width == 0 ||
      height == 0 || width > kMaxDimW || height > kMaxDimH || out == nullptr)
    return false;
  ++g_tick;
  g_last_water = g_tick;
  if (!g_target.materials) {
    g_target.materials =
        compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, (1ull << 21) * 16,
                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (!g_target.materials) return false;
    g_target.materials->SetName(L"FF7RT water surface materials");
  }
  g_target.stamp = static_cast<uint32_t>(g_tick);
  if (!g_retired.empty()) DrainRetiredLocked();
  if (g_target.gbuf != nullptr && g_target.depth != nullptr && g_target.reflect != nullptr && width <= g_target.width &&
      height <= g_target.height) {
    *out = g_target;
    return true;
  }

  const uint32_t alloc_w = std::max(width, g_target.width);
  const uint32_t alloc_h = std::max(height, g_target.height);
  ID3D12Resource* gbuf = MakeTexture2D(device, alloc_w, alloc_h, DXGI_FORMAT_R16G16B16A16_FLOAT, L"FF7RT water Gbuf");
  ID3D12Resource* depth = MakeTexture2D(device, alloc_w, alloc_h, DXGI_FORMAT_R32_FLOAT, L"FF7RT water Depth");
  const uint64_t bytes = 16ull + uint64_t{alloc_w} * alloc_h * 16ull;
  ID3D12Resource* reflect = compute::MakeBuffer(
      device, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (gbuf == nullptr || depth == nullptr || reflect == nullptr) {
    if (gbuf != nullptr) gbuf->Release();
    if (depth != nullptr) depth->Release();
    if (reflect != nullptr) reflect->Release();
    return false;
  }
  reflect->SetName(L"FF7RT water Reflect");

  if (g_target.gbuf != nullptr) g_retired.push_back({g_target.gbuf, g_tick});
  if (g_target.depth != nullptr) g_retired.push_back({g_target.depth, g_tick});
  if (g_target.reflect != nullptr) g_retired.push_back({g_target.reflect, g_tick});

  g_desc_slot = (g_desc_slot + 1) % kDescSlots;
  const uint32_t pair_index = g_desc_slot * 2;

  // RTVs: [0] WaterGbuf, [1] WaterDepth in this ring slot (never overwriting in-flight descriptor slots).
  D3D12_CPU_DESCRIPTOR_HANDLE rtv_start = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
  rtv_start.ptr += SIZE_T{pair_index} * g_rtv_inc;
  D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_start;
  device->CreateRenderTargetView(gbuf, nullptr, rtv);
  rtv.ptr += g_rtv_inc;
  device->CreateRenderTargetView(depth, nullptr, rtv);

  // SRVs: [0] WaterDepth (t0), [1] WaterGbuf (t1) in this ring slot.
  D3D12_SHADER_RESOURCE_VIEW_DESC srv_d = {};
  srv_d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv_d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv_d.Texture2D.MipLevels = 1;
  D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu = g_srv_heap->GetCPUDescriptorHandleForHeapStart();
  srv_cpu.ptr += SIZE_T{pair_index} * g_srv_inc;
  srv_d.Format = DXGI_FORMAT_R32_FLOAT;
  device->CreateShaderResourceView(depth, &srv_d, srv_cpu);
  srv_cpu.ptr += g_srv_inc;
  srv_d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  device->CreateShaderResourceView(gbuf, &srv_d, srv_cpu);

  D3D12_GPU_DESCRIPTOR_HANDLE srv_start = g_srv_heap->GetGPUDescriptorHandleForHeapStart();
  srv_start.ptr += UINT64{pair_index} * g_srv_inc;

  g_target = {gbuf, depth, reflect, g_target.materials, g_target.stamp, rtv_start, srv_start, alloc_w, alloc_h};
  *out = g_target;
  return true;
}

// Only after a recent water draw. The composite still owns all four G-buffer descriptors here.
void Learn(ID3D12GraphicsCommandList* list, const gi::LightInputs& in) {
  std::lock_guard lock(g_mutex);
  if (!g_learn || !g_target.materials || g_tick - g_last_water > 8 || !in.velocity.ptr) return;
  gi::LightInputs k = in;
  k.samples_pitch = static_cast<uint32_t>(g_tick);
  probes::RecordBegin(list);
  D3D12_RESOURCE_BARRIER order = {};
  order.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  order.UAV.pResource = g_target.materials;
  list->ResourceBarrier(1, &order);
  probes::RecordWithProbes(list, k, g_learn, 0, g_target.materials->GetGPUVirtualAddress(), (k.width + 31) / 32,
                           (k.height + 31) / 32);
  list->ResourceBarrier(1, &order);
  probes::RecordEnd(list);
}

void BeginGbuf(ID3D12GraphicsCommandList* list, const Target& target) {
  D3D12_RESOURCE_BARRIER b[2] = {};
  b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b[0].Transition.pResource = target.gbuf;
  b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
  b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
  b[1] = b[0];
  b[1].Transition.pResource = target.depth;
  list->ResourceBarrier(2, b);

  // Clear WaterDepth to 0 (non-water pixels skipped in WaterReflectCS).
  const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  D3D12_CPU_DESCRIPTOR_HANDLE depth_rtv = target.rtv_start;
  depth_rtv.ptr += g_rtv_inc;
  list->ClearRenderTargetView(depth_rtv, zero, 0, nullptr);
}

void RecordTrace(ID3D12GraphicsCommandList* list, const Target& target, const gi::LightInputs& base_in, bool emissive,
                 uint32_t detail_test) {
  if (g_pso == nullptr || g_srv_heap == nullptr || target.gbuf == nullptr || target.depth == nullptr ||
      target.reflect == nullptr)
    return;

  D3D12_RESOURCE_BARRIER b_in[3] = {};
  b_in[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_in[0].Transition.pResource = target.gbuf;
  b_in[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_in[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
  b_in[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  b_in[1] = b_in[0];
  b_in[1].Transition.pResource = target.depth;
  b_in[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_in[2].Transition.pResource = target.reflect;
  b_in[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_in[2].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
  b_in[2].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  list->ResourceBarrier(3, b_in);

  ID3D12DescriptorHeap* heaps[1] = {g_srv_heap};
  list->SetDescriptorHeaps(1, heaps);

  gi::LightInputs in = base_in;
  D3D12_GPU_DESCRIPTOR_HANDLE srv = target.srv_start;
  in.depth = srv;
  srv.ptr += g_srv_inc;
  in.gbuffer_a = srv;
  in.gbuffer_b = {0};
  in.b = {0};
  in.velocity = {0};
  in.out_pitch = target.width;
  in.samples_pitch = target.stamp;
  in.rays = (in.rays & ~0xFFFFu) | (emissive ? 0x80u : 0u) | (detail_test & 63u);

  probes::RecordBegin(list);
  probes::RecordWithProbes(list, in, g_pso, target.reflect->GetGPUVirtualAddress(),
                           target.materials->GetGPUVirtualAddress(), (in.width + 7) / 8, (in.height + 7) / 8);
  probes::RecordEnd(list);

  D3D12_RESOURCE_BARRIER b_out[3] = {};
  b_out[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_out[0].Transition.pResource = target.reflect;
  b_out[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_out[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  b_out[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  b_out[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b_out[1].Transition.pResource = target.gbuf;
  b_out[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b_out[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  b_out[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
  b_out[2] = b_out[1];
  b_out[2].Transition.pResource = target.depth;
  list->ResourceBarrier(3, b_out);
}

void EndShade(ID3D12GraphicsCommandList* list, const Target& target) {
  Barrier(list, target.reflect, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
}

}  // namespace ff7rt::water
