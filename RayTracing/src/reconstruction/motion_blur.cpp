// SPDX-License-Identifier: MIT

#include "reconstruction/motion_blur.hpp"

#include <mutex>

#include "gpu/compute.hpp"
#include "kMotionBlur.h"
#include "kMotionKeep.h"
#include "kMotionUnpack.h"

namespace ff7rt::motion_blur {
namespace {

constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr uint64_t kOnePicture = 5;   // presents between a picture's blur and its upscaler, frame generation's too
constexpr uint64_t kAskedLately = 8;  // presents since the last Sharp: none for longer, and nothing is kept
constexpr uint32_t kSlots = 8;        // sets of views: more than the frames in flight
constexpr uint32_t kViews = 11;       // a set: Unpack's three written, then each pass's three read and one written
constexpr uint32_t kTile = 16;        // motion_blur.hlsl

std::mutex g_mutex;
ID3D12RootSignature* g_keep_root = nullptr;
ID3D12PipelineState* g_keep = nullptr;
ID3D12RootSignature* g_unpack_root = nullptr;
ID3D12PipelineState* g_unpack = nullptr;
ID3D12RootSignature* g_blur_root = nullptr;
ID3D12PipelineState* g_blur = nullptr;
ID3D12DescriptorHeap* g_heap = nullptr;
UINT g_step = 0;
bool g_failed = false;              // the passes on the list's device were not made
ID3D12Resource* g_kept = nullptr;   // as motion_blur.hlsl lays it out, at rest in COMMON
ID3D12Resource* g_sharp = nullptr;  // the textures of it, all at rest in kRead
ID3D12Resource* g_motion = nullptr;
ID3D12Resource* g_longest = nullptr;
ID3D12Resource* g_between = nullptr;  // the picture between the two passes, at rest in kRead
uint32_t g_width = 0, g_height = 0;   // of the upscaler's input at the last Sharp
uint32_t g_kept_width = 0, g_kept_height = 0;
ID3D12Resource* g_target = nullptr;  // the last draw's (compared, never used)
uint64_t g_asked_at = 0;             // presents at the last Sharp
bool g_have = false;                 // a blur is kept, and no Sharp since
uint64_t g_have_at = 0;              // presents then
bool g_unpacked = false;             // Sharp gave this picture's colour, and no Blur since
ff7r::gpu::ResourcePool<2> g_uses;
ff7r::gpu::TextureExport g_export;
uint32_t g_slot = 0;

template <typename T>
void Let(T** p) {
  compute::Release(*p);
  *p = nullptr;
}

uint32_t Tiles(uint32_t pixels) {
  return (pixels + kTile - 1) / kTile;
}

uint64_t KeptBytes(uint32_t width, uint32_t height) {
  return 16 + uint64_t{Tiles(width)} * Tiles(height) * 8 + uint64_t{width} * height * 12;
}

bool MakeThePasses(ID3D12Device* device, std::string* why) {
  static const D3D12_DESCRIPTOR_RANGE1 three_written = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, kVolatile, 0};
  static const D3D12_DESCRIPTOR_RANGE1 three_read = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, kVolatile, 0};
  static const D3D12_DESCRIPTOR_RANGE1 one_written = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kVolatile, 0};
  g_unpack_root =
      compute::MakeRootSignature(device,
                                 {compute::RootTable(&three_written),
                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0), compute::RootConstants(0, 0, 5)},
                                 "the colour before the motion blur", why);
  if (g_unpack_root == nullptr) return false;
  g_unpack = compute::MakePipeline(device, g_unpack_root, kMotionUnpack, sizeof(kMotionUnpack),
                                   "the colour before the motion blur", why);
  if (g_unpack == nullptr) return false;
  D3D12_STATIC_SAMPLER_DESC linear = {};
  linear.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
  linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  linear.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
  linear.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  g_blur_root =
      compute::MakeRootSignature(device,
                                 {compute::RootTable(&three_read), compute::RootTable(&one_written),
                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 3), compute::RootConstants(0, 0, 5)},
                                 "the motion blur", why, D3D12_ROOT_SIGNATURE_FLAG_NONE, &linear);
  if (g_blur_root == nullptr) return false;
  g_blur = compute::MakePipeline(device, g_blur_root, kMotionBlur, sizeof(kMotionBlur), "the motion blur", why);
  if (g_blur == nullptr) return false;
  D3D12_DESCRIPTOR_HEAP_DESC heap = {};
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap.NumDescriptors = kViews * kSlots;
  heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_heap)))) {
    *why = "the motion blur's descriptor heap was not made";
    return false;
  }
  g_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  return true;
}

// `texture` made anew where it is of another size or format.
bool Fit(ID3D12Device* device, ID3D12Resource** texture, uint32_t width, uint32_t height, DXGI_FORMAT format,
         const wchar_t* name) {
  if (*texture != nullptr) {
    const D3D12_RESOURCE_DESC made = (*texture)->GetDesc();
    if (made.Width != width || made.Height != height || made.Format != format) Let(texture);
  }
  if (*texture == nullptr) *texture = compute::MakeTexture(device, width, height, format, kRead, name);
  return *texture != nullptr;
}

DXGI_FORMAT Typed(DXGI_FORMAT format) {
  return format == DXGI_FORMAT_R16G16B16A16_TYPELESS ? DXGI_FORMAT_R16G16B16A16_FLOAT : format;
}

D3D12_CPU_DESCRIPTOR_HANDLE CpuView(uint32_t view) {
  D3D12_CPU_DESCRIPTOR_HANDLE at = g_heap->GetCPUDescriptorHandleForHeapStart();
  at.ptr += SIZE_T{g_slot * kViews + view} * g_step;
  return at;
}

D3D12_GPU_DESCRIPTOR_HANDLE GpuView(uint32_t view) {
  D3D12_GPU_DESCRIPTOR_HANDLE at = g_heap->GetGPUDescriptorHandleForHeapStart();
  at.ptr += UINT64{g_slot * kViews + view} * g_step;
  return at;
}

void ReadView(ID3D12Device* device, ID3D12Resource* texture, uint32_t at) {
  D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
  view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Texture2D.MipLevels = 1;
  view.Format = Typed(texture->GetDesc().Format);
  device->CreateShaderResourceView(texture, &view, CpuView(at));
}

void WriteView(ID3D12Device* device, ID3D12Resource* texture, uint32_t at) {
  D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
  view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  view.Format = Typed(texture->GetDesc().Format);
  device->CreateUnorderedAccessView(texture, nullptr, &view, CpuView(at));
}

void Turn(ID3D12GraphicsCommandList* list, ID3D12Resource* texture, D3D12_RESOURCE_STATES to) {
  compute::Transition(list, texture, to == kWrite ? kRead : kWrite, to);
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  std::lock_guard lock(g_mutex);
  static const D3D12_DESCRIPTOR_RANGE1 read[3] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, kVolatile, 0},
                                                  {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, kVolatile, 0},
                                                  {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, kVolatile, 0}};
  g_keep_root =
      compute::MakeRootSignature(device,
                                 {compute::RootTable(&read[0]), compute::RootTable(&read[1]),
                                  compute::RootTable(&read[2]), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0),
                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1), compute::RootConstants(0, 0, 5)},
                                 "the motion blur kept", error);
  if (g_keep_root == nullptr) return false;
  g_keep = compute::MakePipeline(device, g_keep_root, kMotionKeep, sizeof(kMotionKeep), "the motion blur kept", error);
  return g_keep != nullptr;
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  g_uses = {};
  g_export = {};
  Let(&g_keep);
  Let(&g_keep_root);
  Let(&g_unpack);
  Let(&g_unpack_root);
  Let(&g_blur);
  Let(&g_blur_root);
  Let(&g_heap);
  for (ID3D12Resource** r : {&g_kept, &g_sharp, &g_motion, &g_longest, &g_between}) Let(r);
  g_failed = g_have = g_unpacked = false;
  g_width = g_height = g_kept_width = g_kept_height = 0;
  g_target = nullptr;
}

bool Asked(uint64_t present) {
  std::lock_guard lock(g_mutex);
  return g_keep != nullptr && !g_failed && g_width != 0 && present - g_asked_at <= kAskedLately;
}

bool Wanted(uint64_t present) {
  if (!Asked(present)) return false;
  std::lock_guard lock(g_mutex);
  return !g_have || present - g_have_at > kOnePicture;  // (or no Sharp took it: that picture had no Ray Reconstruction)
}

bool Keep(ID3D12GraphicsCommandList* list, const Inputs& in, uint64_t present, std::string* why) {
  std::lock_guard lock(g_mutex);
  if (g_keep == nullptr || g_width == 0 || in.color.ptr == 0 || in.velocity_flat.ptr == 0 ||
      in.velocity_tile.ptr == 0 || in.globals == 0) {
    *why = "the motion blur's inputs are not all known";
    return false;
  }
  if (g_kept == nullptr || g_kept_width != g_width || g_kept_height != g_height) {
    ID3D12Device* device = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {
      *why = "no device";
      return false;
    }
    Let(&g_kept);
    g_kept = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, KeptBytes(g_width, g_height),
                                 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    device->Release();
    if (g_kept == nullptr) {
      *why = "the motion blur's buffer was not made";
      return false;
    }
    g_kept->SetName(L"FF7RT motion blur kept");
    g_kept_width = g_width;
    g_kept_height = g_height;
  }
  ff7r::gpu::MarkRecording recording;
  if (!g_uses.Pin(recording, list, g_kept)) {
    *why = "blur input completion slot unavailable";
    return false;
  }
  compute::Transition(list, g_kept, D3D12_RESOURCE_STATE_COMMON, kWrite);
  list->SetComputeRootSignature(g_keep_root);
  list->SetComputeRootDescriptorTable(0, in.color);
  list->SetComputeRootDescriptorTable(1, in.velocity_flat);
  list->SetComputeRootDescriptorTable(2, in.velocity_tile);
  list->SetComputeRootUnorderedAccessView(3, g_kept->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(4, in.globals);
  const uint32_t constants[5] = {g_width, g_height, 0, 0, 0};
  list->SetComputeRoot32BitConstants(5, 5, constants, 0);
  list->SetPipelineState(g_keep);
  list->Dispatch((g_width + 7) / 8, (g_height + 7) / 8, 1);
  compute::Transition(list, g_kept, kWrite, D3D12_RESOURCE_STATE_COMMON);
  g_have = true;
  g_have_at = present;
  return true;
}

void DrawnInto(ID3D12Resource* target) {
  std::lock_guard lock(g_mutex);
  g_target = target;
}

ID3D12Resource* Sharp(ID3D12GraphicsCommandList* list, ID3D12Resource* blurred, uint64_t present, std::string* why,
                      ff7r::gpu::TextureAccess access) {
  std::lock_guard lock(g_mutex);
  g_unpacked = false;
  if (g_keep == nullptr || g_failed || blurred == nullptr) {
    *why = "the passes were not made";
    return nullptr;
  }
  const D3D12_RESOURCE_DESC desc = blurred->GetDesc();
  const uint32_t width = static_cast<uint32_t>(desc.Width), height = desc.Height;
  const bool have = g_have && present - g_have_at <= kOnePicture && g_target == blurred;
  const bool same = g_kept_width == width && g_kept_height == height;
  g_have = false;
  g_asked_at = present;
  g_width = width;
  g_height = height;
  if (!have || !same) {
    *why = have ? "the colour kept was of another size" : "no motion blur this frame";
    return nullptr;
  }
  ID3D12Device* device = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {
    *why = "no device";
    return nullptr;
  }
  if (g_blur == nullptr && !MakeThePasses(device, why)) {
    g_failed = true;
    device->Release();
    return nullptr;
  }
  if (!Fit(device, &g_sharp, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, L"FF7RT colour before the motion blur") ||
      !Fit(device, &g_motion, width, height, DXGI_FORMAT_R16G16_FLOAT, L"FF7RT motion and depth to blur by") ||
      !Fit(device, &g_longest, Tiles(width), Tiles(height), DXGI_FORMAT_R16G16B16A16_FLOAT,
           L"FF7RT longest motion to blur by")) {
    device->Release();
    *why = "its textures were not made";
    return nullptr;
  }
  g_slot = g_uses.FreeDescriptor(kSlots);
  ff7r::gpu::MarkRecording recording;
  if (g_slot == kSlots || !g_uses.Pin(recording, list, g_sharp, g_motion, g_longest, g_slot, g_kept)) {
    device->Release();
    *why = "motion unpack completion slot unavailable";
    return nullptr;
  }
  WriteView(device, g_sharp, 0);
  WriteView(device, g_motion, 1);
  WriteView(device, g_longest, 2);
  device->Release();

  compute::Transition(list, g_kept, D3D12_RESOURCE_STATE_COMMON, kRead);
  for (ID3D12Resource* t : {g_sharp, g_motion, g_longest}) Turn(list, t, kWrite);
  list->SetDescriptorHeaps(1, &g_heap);
  list->SetComputeRootSignature(g_unpack_root);
  list->SetComputeRootDescriptorTable(0, GpuView(0));
  list->SetComputeRootShaderResourceView(1, g_kept->GetGPUVirtualAddress());
  const uint32_t constants[5] = {width, height, 0, 0, 0};
  list->SetComputeRoot32BitConstants(2, 5, constants, 0);
  list->SetPipelineState(g_unpack);
  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  for (ID3D12Resource* t : {g_sharp, g_motion, g_longest}) Turn(list, t, kRead);
  compute::Transition(list, g_kept, kRead, D3D12_RESOURCE_STATE_COMMON);
  g_unpacked = true;
  return g_export.Get(g_sharp, access);
}

bool Blur(ID3D12GraphicsCommandList* list, ID3D12Resource* picture, uint32_t width, uint32_t height, std::string* why) {
  std::lock_guard lock(g_mutex);
  if (!g_unpacked || picture == nullptr) {
    *why = "no motion blur kept for this picture";
    return false;
  }
  g_unpacked = false;
  const D3D12_RESOURCE_DESC desc = picture->GetDesc();
  if (width == 0 || height == 0 || width != desc.Width || height != desc.Height) {
    *why = "the picture is not the whole of its texture";
    return false;
  }
  ID3D12Device* device = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {
    *why = "no device";
    return false;
  }
  if (!Fit(device, &g_between, width, height, Typed(desc.Format), L"FF7RT picture between the motion blur's passes")) {
    device->Release();
    *why = "the texture between the passes was not made";
    return false;
  }
  ff7r::gpu::MarkRecording recording;
  if (!g_uses.Pin(recording, list, g_between, g_motion, g_longest, g_slot, picture)) {
    device->Release();
    *why = "motion blur completion slot unavailable";
    return false;
  }
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const uint32_t first = 3 + pass * 4;
    ReadView(device, pass == 0 ? picture : g_between, first);
    ReadView(device, g_motion, first + 1);
    ReadView(device, g_longest, first + 2);
    WriteView(device, pass == 0 ? g_between : picture, first + 3);
  }
  device->Release();

  compute::Transition(list, g_kept, D3D12_RESOURCE_STATE_COMMON, kRead);
  list->SetDescriptorHeaps(1, &g_heap);
  list->SetComputeRootSignature(g_blur_root);
  list->SetComputeRootShaderResourceView(2, g_kept->GetGPUVirtualAddress());
  list->SetPipelineState(g_blur);
  uint32_t constants[5] = {g_kept_width, g_kept_height, width, height, 0};
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const uint32_t first = 3 + pass * 4;
    constants[4] = pass;
    if (pass == 0) {
      Turn(list, picture, kRead);
      Turn(list, g_between, kWrite);
    } else {
      Turn(list, g_between, kRead);
      Turn(list, picture, kWrite);
    }
    list->SetComputeRootDescriptorTable(0, GpuView(first));
    list->SetComputeRootDescriptorTable(1, GpuView(first + 3));
    list->SetComputeRoot32BitConstants(3, 5, constants, 0);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  }
  compute::UavBarrier(list);  // (what the game does next with the picture)
  compute::Transition(list, g_kept, kRead, D3D12_RESOURCE_STATE_COMMON);
  return true;
}

}  // namespace ff7rt::motion_blur
