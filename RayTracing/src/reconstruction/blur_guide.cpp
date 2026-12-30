// SPDX-License-Identifier: MIT

#include "reconstruction/blur_guide.hpp"

#include <mutex>

#include "gpu/compute.hpp"
#include "kBlurGuide.h"
#include "kBlurKeep.h"

namespace ff7rt::blur_guide {
namespace {

constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
constexpr uint64_t kOnePicture = 5;  // presents between a picture's first blur and its upscaler, frame generation's too
constexpr uint64_t kAskedLately = 8;  // presents since the last Make: none for longer, and nothing is kept
constexpr uint32_t kSlots = 8;        // pairs of views: more than the frames in flight

std::mutex g_mutex;
ID3D12RootSignature* g_keep_root = nullptr;
ID3D12PipelineState* g_keep = nullptr;
ID3D12RootSignature* g_make_root = nullptr;
ID3D12PipelineState* g_make = nullptr;
ID3D12DescriptorHeap* g_heap = nullptr;
bool g_make_failed = false;
ID3D12Resource* g_kept = nullptr;    // the colour before the blurs, a word a pixel, at rest in COMMON
ID3D12Resource* g_guide = nullptr;   // at rest in NON_PIXEL_SHADER_RESOURCE
uint32_t g_width = 0, g_height = 0;  // of the upscaler's input at the last Make
uint32_t g_kept_width = 0, g_kept_height = 0;
uint64_t g_asked_at = 0;  // presents at the last Make
bool g_have = false;      // a colour is kept, and no Make since
uint64_t g_have_at = 0;   // presents then
ff7r::gpu::ResourcePool<2> g_uses;
ff7r::gpu::TextureExport g_export;

template <typename T>
void Let(T** p) {
  compute::Release(*p);
  *p = nullptr;
}

bool MakeThePass(ID3D12Device* device, std::string* why) {
  static const D3D12_DESCRIPTOR_RANGE1 read = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, kVolatile, 0};
  static const D3D12_DESCRIPTOR_RANGE1 write = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kVolatile, 0};
  g_make_root =
      compute::MakeRootSignature(device,
                                 {compute::RootTable(&read), compute::RootTable(&write),
                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1), compute::RootConstants(0, 0, 2)},
                                 "the blur guide", why);
  if (g_make_root == nullptr) return false;
  g_make = compute::MakePipeline(device, g_make_root, kBlurGuide, sizeof(kBlurGuide), "the blur guide", why);
  if (g_make == nullptr) return false;
  D3D12_DESCRIPTOR_HEAP_DESC heap = {};
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap.NumDescriptors = 2 * kSlots;
  heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_heap)))) {
    *why = "the blur guide's descriptor heap was not made";
    return false;
  }
  return true;
}

DXGI_FORMAT ColorView(DXGI_FORMAT format) {
  return format == DXGI_FORMAT_R16G16B16A16_TYPELESS ? DXGI_FORMAT_R16G16B16A16_FLOAT : format;
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  std::lock_guard lock(g_mutex);
  static const D3D12_DESCRIPTOR_RANGE1 read = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, kVolatile, 0};
  g_keep_root = compute::MakeRootSignature(
      device,
      {compute::RootTable(&read), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), compute::RootConstants(0, 0, 2)},
      "the colour kept before the blurs", error);
  if (g_keep_root == nullptr) return false;
  g_keep = compute::MakePipeline(device, g_keep_root, kBlurKeep, sizeof(kBlurKeep), "the colour kept before the blurs",
                                 error);
  return g_keep != nullptr;
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  g_uses = {};
  g_export = {};
  Let(&g_keep);
  Let(&g_keep_root);
  Let(&g_make);
  Let(&g_make_root);
  Let(&g_heap);
  Let(&g_kept);
  Let(&g_guide);
  g_make_failed = g_have = false;
  g_width = g_height = g_kept_width = g_kept_height = 0;
}

bool ready() {
  std::lock_guard lock(g_mutex);
  return g_keep != nullptr;
}

bool Wanted(uint64_t present) {
  std::lock_guard lock(g_mutex);
  if (g_keep == nullptr || g_width == 0 || present - g_asked_at > kAskedLately) return false;
  return !g_have || present - g_have_at > kOnePicture;  // (or no Make took it: that picture had no Ray Reconstruction)
}

bool Keep(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE sharp, uint64_t present, std::string* why) {
  std::lock_guard lock(g_mutex);
  if (g_keep == nullptr || g_width == 0 || sharp.ptr == 0) {
    *why = "nothing asked for it";
    return false;
  }
  if (g_kept == nullptr || g_kept_width != g_width || g_kept_height != g_height) {
    ID3D12Device* device = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {
      *why = "no device";
      return false;
    }
    Let(&g_kept);
    g_kept = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{g_width} * g_height * 4,
                                 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    device->Release();
    if (g_kept == nullptr) {
      *why = "its buffer was not made";
      return false;
    }
    g_kept->SetName(L"FF7RT colour before the blurs");
    g_kept_width = g_width;
    g_kept_height = g_height;
  }
  ff7r::gpu::MarkRecording recording;
  if (!g_uses.Pin(recording, list, g_kept)) {
    *why = "blur input completion slot unavailable";
    return false;
  }
  compute::Transition(list, g_kept, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->SetComputeRootSignature(g_keep_root);
  list->SetComputeRootDescriptorTable(0, sharp);
  list->SetComputeRootUnorderedAccessView(1, g_kept->GetGPUVirtualAddress());
  const uint32_t size[2] = {g_width, g_height};
  list->SetComputeRoot32BitConstants(2, 2, size, 0);
  list->SetPipelineState(g_keep);
  list->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
  compute::Transition(list, g_kept, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  g_have = true;
  g_have_at = present;
  return true;
}

ID3D12Resource* Make(ID3D12GraphicsCommandList* list, ID3D12Resource* blurred, uint64_t present, std::string* why,
                     ff7r::gpu::TextureAccess access) {
  std::lock_guard lock(g_mutex);
  if (g_keep == nullptr || blurred == nullptr) {
    *why = "the pass was not made";
    return nullptr;
  }
  const D3D12_RESOURCE_DESC desc = blurred->GetDesc();
  const uint32_t width = static_cast<uint32_t>(desc.Width), height = desc.Height;
  const bool have = g_have && present - g_have_at <= kOnePicture;
  const bool same = g_kept_width == width && g_kept_height == height;
  g_have = false;
  g_asked_at = present;
  g_width = width;
  g_height = height;
  if (!have || !same) {
    *why = have ? "the colour kept was of another size" : "no blur this frame";
    return nullptr;
  }
  if (g_make_failed) {
    *why = "the pass was not made";
    return nullptr;
  }
  ID3D12Device* device = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {
    *why = "no device";
    return nullptr;
  }
  if (g_make == nullptr && !MakeThePass(device, why)) {
    g_make_failed = true;
    device->Release();
    return nullptr;
  }
  if (g_guide != nullptr) {
    const D3D12_RESOURCE_DESC made = g_guide->GetDesc();
    if (made.Width != width || made.Height != height) Let(&g_guide);
  }
  if (g_guide == nullptr)
    g_guide = compute::MakeTexture(device, width, height, DXGI_FORMAT_R16_FLOAT,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, L"FF7RT blur guide");
  if (g_guide == nullptr) {
    device->Release();
    *why = "its texture was not made";
    return nullptr;
  }
  const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const uint32_t slot = g_uses.FreeDescriptor(kSlots);
  ff7r::gpu::MarkRecording recording;
  if (slot == kSlots || !g_uses.Pin(recording, list, g_guide, g_kept, blurred, slot)) {
    device->Release();
    *why = "blur guide completion slot unavailable";
    return nullptr;
  }
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = g_heap->GetCPUDescriptorHandleForHeapStart();
  D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_heap->GetGPUDescriptorHandleForHeapStart();
  cpu.ptr += SIZE_T{slot} * 2 * step;
  gpu.ptr += UINT64{slot} * 2 * step;
  D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
  view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Texture2D.MipLevels = 1;
  view.Format = ColorView(desc.Format);
  device->CreateShaderResourceView(blurred, &view, cpu);
  cpu.ptr += step;
  device->CreateUnorderedAccessView(g_guide, nullptr, nullptr, cpu);
  device->Release();

  compute::Transition(list, g_kept, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(list, g_guide, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->SetDescriptorHeaps(1, &g_heap);
  list->SetComputeRootSignature(g_make_root);
  list->SetComputeRootDescriptorTable(0, gpu);
  gpu.ptr += step;
  list->SetComputeRootDescriptorTable(1, gpu);
  list->SetComputeRootShaderResourceView(2, g_kept->GetGPUVirtualAddress());
  const uint32_t size[2] = {width, height};
  list->SetComputeRoot32BitConstants(3, 2, size, 0);
  list->SetPipelineState(g_make);
  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  compute::Transition(list, g_guide, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  compute::Transition(list, g_kept, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  return g_export.Get(g_guide, access);
}

}  // namespace ff7rt::blur_guide
