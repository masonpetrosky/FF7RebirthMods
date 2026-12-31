// SPDX-License-Identifier: MIT

#include "atmosphere/shown_sky.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <mutex>

#include "atmosphere/sky_shape.h"
#include "common/gpu_markers.hpp"
#include "gpu/compute.hpp"
#include "kShownSky.h"

namespace ff7rt::shown_sky {
namespace {

constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
constexpr uint32_t kSlots = 8;                // looks on their way back: more than the frames in flight
constexpr uint32_t kLeastPixels = 4;          // of 2,560: a van's window
constexpr float kLowest = -20, kSteps = 256;  // shown_sky.hlsl's
constexpr uint64_t kSums = 20 * kSkyParts;    // shown_sky.hlsl's
constexpr uint32_t kViewConstants = 16;       // four of four, after the other four

std::mutex g_mutex;
ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_pipeline = nullptr;
ID3D12DescriptorHeap* g_heap = nullptr;  // a pair of views a slot
ID3D12Resource* g_sums = nullptr;
ID3D12Resource* g_readback = nullptr;
const uint8_t* g_mapped = nullptr;
UINT g_step = 0;
ff7r::gpu::ReadbackRing<kSlots> g_ring;
ShownSky g_last;
uint64_t g_looks = 0;  // recorded so far
float g_view[kViewConstants] = {};

DXGI_FORMAT DepthView(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
      return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
      return DXGI_FORMAT_R32_FLOAT;
    default:
      return format;
  }
}

DXGI_FORMAT ColorView(DXGI_FORMAT format) {
  return format == DXGI_FORMAT_R16G16B16A16_TYPELESS ? DXGI_FORMAT_R16G16B16A16_FLOAT : format;
}

void Release() {
  if (g_readback != nullptr && g_mapped != nullptr) {
    const D3D12_RANGE none = {0, 0};
    g_readback->Unmap(0, &none);
  }
  g_mapped = nullptr;
  for (IUnknown* p :
       {static_cast<IUnknown*>(g_pipeline), static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_heap),
        static_cast<IUnknown*>(g_sums), static_cast<IUnknown*>(g_readback)})
    compute::Release(p);
  g_pipeline = nullptr;
  g_root = nullptr;
  g_heap = nullptr;
  g_sums = g_readback = nullptr;
  g_ring = {};
  g_last = {};
  g_looks = 0;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  std::lock_guard lock(g_mutex);
  Release();
  static const D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, kVolatile, 0};
  g_root = compute::MakeRootSignature(device,
                                      {compute::RootTable(&range), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0),
                                       compute::RootConstants(0, 0, 4 + kViewConstants)},
                                      "the shown sky's", error);
  if (g_root == nullptr) return false;
  g_pipeline = compute::MakePipeline(device, g_root, kShownSky, sizeof(kShownSky), "the shown sky", error);
  if (g_pipeline == nullptr) {
    Release();
    return false;
  }
  D3D12_DESCRIPTOR_HEAP_DESC heap = {};
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap.NumDescriptors = 2 * kSlots;
  heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  g_sums = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kSums, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_COMMON);
  g_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, kSums * kSlots, D3D12_RESOURCE_FLAG_NONE,
                                   D3D12_RESOURCE_STATE_COPY_DEST);
  void* mapped = nullptr;
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_heap))) || g_sums == nullptr ||
      g_readback == nullptr || FAILED(g_readback->Map(0, nullptr, &mapped)) || mapped == nullptr) {
    *error = "the shown sky's buffers were not made";
    Release();
    return false;
  }
  g_mapped = static_cast<const uint8_t*>(mapped);
  g_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  g_sums->SetName(L"FF7RT shown sky");
  return true;
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  Release();
}

bool ready() {
  std::lock_guard lock(g_mutex);
  return g_mapped != nullptr;
}

void SetView(const float to_clip[16], const float to_sun[3]) {
  float view[kViewConstants] = {};  // the way of a point (x, y) of the screen is ahead + across x + up y
  if (to_clip != nullptr) {
    for (int column = 0; column < 2; ++column) {
      float square = 0;
      for (int a = 0; a < 3; ++a) square += to_clip[a * 4 + column] * to_clip[a * 4 + column];
      for (int a = 0; a < 3; ++a) view[4 * column + a] = to_clip[a * 4 + column] / std::max(square, 1e-12f);
    }
    for (int a = 0; a < 3; ++a) view[8 + a] = to_clip[a * 4 + 3];
  }
  std::copy(to_sun, to_sun + 3, view + 12);
  static float height = -2, mean = 1;  // (its sum takes some 10 us)
  std::lock_guard lock(g_mutex);
  if (std::fabs(to_sun[2] - height) > 1e-3f) {
    height = to_sun[2];
    mean = ClearSkyMean(height);
  }
  view[15] = 1 / mean;
  std::copy(view, view + kViewConstants, g_view);
}

void Record(ID3D12GraphicsCommandList* list, ID3D12Resource* color, ID3D12Resource* depth, uint32_t width,
            uint32_t height, float pre_exposure) {
  std::lock_guard lock(g_mutex);
  if (g_mapped == nullptr || color == nullptr || depth == nullptr || width == 0 || height == 0 || !(pre_exposure > 0))
    return;
  ID3D12Device* device = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
  ff7r::gpu::MarkRecording end;
  if (!g_ring.Begin(g_looks, list, end)) {
    device->Release();
    return;
  }
  const uint32_t slot = static_cast<uint32_t>(g_looks % kSlots);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = g_heap->GetCPUDescriptorHandleForHeapStart();
  D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_heap->GetGPUDescriptorHandleForHeapStart();
  cpu.ptr += SIZE_T{slot} * 2 * g_step;
  gpu.ptr += UINT64{slot} * 2 * g_step;
  D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
  view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Texture2D.MipLevels = 1;
  view.Format = ColorView(color->GetDesc().Format);
  device->CreateShaderResourceView(color, &view, cpu);
  cpu.ptr += g_step;
  view.Format = DepthView(depth->GetDesc().Format);
  device->CreateShaderResourceView(depth, &view, cpu);
  device->Release();

  compute::Transition(list, g_sums, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->SetDescriptorHeaps(1, &g_heap);
  list->SetComputeRootSignature(g_root);
  list->SetComputeRootDescriptorTable(0, gpu);
  list->SetComputeRootUnorderedAccessView(1, g_sums->GetGPUVirtualAddress());
  list->SetPipelineState(g_pipeline);
  uint32_t constants[4] = {width, height, 0, 1};
  std::memcpy(&constants[2], &pre_exposure, 4);
  list->SetComputeRoot32BitConstants(2, 4, constants, 0);
  list->SetComputeRoot32BitConstants(2, kViewConstants, g_view, 4);
  list->Dispatch(1, 1, 1);
  compute::UavBarrier(list);
  constants[3] = 0;
  list->SetComputeRoot32BitConstants(2, 4, constants, 0);
  list->Dispatch(8, 5, 1);  // 64 x 40 pixels (shown_sky.hlsl)
  compute::Transition(list, g_sums, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->CopyBufferRegion(g_readback, slot * kSums, g_sums, 0, kSums);
  compute::Transition(list, g_sums, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  ++g_looks;
}

ShownSky Read() {
  std::lock_guard lock(g_mutex);
  auto& last = g_last;
  if (g_mapped == nullptr || g_looks < kSlots || !g_ring.Ready(g_looks)) return last;
  uint32_t sums[kSkyParts][5], all[5] = {};
  std::memcpy(sums, g_mapped + (g_looks % kSlots) * kSums, sizeof(sums));  // (the oldest)
  for (const auto& part : sums)
    for (int i = 0; i < 5; ++i) all[i] += part[i];
  if (all[0] < kLeastPixels || g_looks == last.look) return last;
  last.look = g_looks;
  last.points = all[0];
  const auto mean = [](const uint32_t* of, int at) {
    return static_cast<float>(of[at]) / (kSteps * static_cast<float>(of[0])) + kLowest;
  };
  for (int c = 0; c < 3; ++c) last.rgb[c] = std::exp2(mean(all, 1 + c));
  last.clear = std::exp2(mean(all, 4));
  for (int i = 0; i < kSkyParts; ++i) {
    last.parts[i].points = sums[i][0];
    for (int c = 0; c < 3 && sums[i][0] > 0; ++c) last.parts[i].stops[c] = mean(sums[i], 1 + c);
  }
  return last;
}

}  // namespace ff7rt::shown_sky
