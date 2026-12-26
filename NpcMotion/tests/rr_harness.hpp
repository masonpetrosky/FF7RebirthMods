// What the offline Ray Reconstruction tools share (tests/rr_test.cpp, tests/rr_frames.cpp): a D3D12 device with the
// debug layer, textures filled and read back, R11G11B10_FLOAT and half floats on the CPU, NGX initialised the way the
// game initialises it (NVIDIA's static library, the game's DLSS folder on its search path) and the game's super
// resolution feature in the parameter block that then carries every evaluation's inputs, as the game's does.
// SPDX-License-Identifier: MIT

#pragma once

#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs_dlssd.h>
#include <nvsdk_ngx_helpers.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace rrtest {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

// The game's DLSS inputs (docs/recon.md, "DLSS"): 1920x1080 in, 3840x2160 out.
constexpr UINT kW = 1920, kH = 1080, kOutW = 3840, kOutH = 2160;
// The game's G-buffer A, B and C render target formats (NPC Motion's log in game: "G-buffer formats 24/87/91").
constexpr DXGI_FORMAT kGBufferFormats[3] = {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                                            DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};
constexpr D3D12_RESOURCE_STATES kRead =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

inline void OnRrLog(int level, const char* text) {
  printf("  [rr %s] %s\n", level == 0 ? "info" : level == 1 ? "warning" : "error", text);
}

inline void NVSDK_CONV OnNgxLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
  std::string line = message;
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
  if (line.find("rror") != std::string::npos || line.find("arning") != std::string::npos)
    printf("  [ngx] %s\n", line.c_str());
}

struct Gpu {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D12InfoQueue> info;
  UINT64 value = 0;
  HANDLE event = nullptr;
  int errors = 0;
  bool debug_layer = false;

  // The device on the high-performance adapter, with the debug layer when it is installed; false without a device.
  bool Create() {
    ComPtr<ID3D12Debug> debug;
    debug_layer = SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
    if (debug_layer) debug->EnableDebugLayer();
    printf("D3D12 debug layer: %s\n", debug_layer ? "on" : "not available");
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> adapter;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    DXGI_ADAPTER_DESC1 ad = {};
    adapter->GetDesc1(&ad);
    printf("adapter: %ls\n", ad.Description);
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) return false;
    device.As(&info);
    const D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT};
    device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return true;
  }

  void Submit() {
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), ++value);
    fence->SetEventOnCompletion(value, event);
    WaitForSingleObject(event, INFINITE);
    allocator->Reset();
    list->Reset(allocator.Get(), nullptr);
    Messages();
  }

  // Prints the debug layer's warnings and errors since the last call.
  void Messages() {
    if (info == nullptr) return;
    const UINT64 n = info->GetNumStoredMessages();
    for (UINT64 i = 0; i < n; ++i) {
      SIZE_T size = 0;
      info->GetMessage(i, nullptr, &size);
      std::vector<char> buffer(size);
      auto* m = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
      if (FAILED(info->GetMessage(i, m, &size))) continue;
      if (m->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue;
      const bool error = m->Severity <= D3D12_MESSAGE_SEVERITY_ERROR;
      printf("  [d3d12 %s] %s\n", error ? "error" : "warning", m->pDescription);
      if (error) ++errors;
    }
    info->ClearStoredMessages();
  }
};

inline void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES before,
                       D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = r;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  list->ResourceBarrier(1, &b);
}

inline ComPtr<ID3D12Resource> Texture(ID3D12Device* device, UINT w, UINT h, DXGI_FORMAT format,
                                      D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, const wchar_t* name,
                                      const D3D12_CLEAR_VALUE* clear = nullptr) {
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = w;
  desc.Height = h;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Flags = flags;
  ComPtr<ID3D12Resource> r;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear, IID_PPV_ARGS(&r)))) {
    printf("could not create %ls\n", name);
    exit(2);
  }
  r->SetName(name);
  return r;
}

inline ComPtr<ID3D12Resource> Buffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE type) {
  const D3D12_HEAP_PROPERTIES heap = {type};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = size;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> r;
  const D3D12_RESOURCE_STATES state =
      type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST;
  device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r));
  return r;
}

// Fills subresource `sub` of a texture from tightly packed rows of `texel_bytes` a texel (the subresource's own: a
// depth-stencil texture's plane 0 is its depth, 4 bytes), the texture in `before`, left in `after`.
inline void Upload(Gpu& g, ID3D12Resource* texture, const void* texels, size_t texel_bytes,
                   D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after, UINT sub = 0) {
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
  UINT rows;
  UINT64 row_size, total;
  g.device->GetCopyableFootprints(&desc, sub, 1, 0, &fp, &rows, &row_size, &total);
  ComPtr<ID3D12Resource> upload = Buffer(g.device.Get(), total, D3D12_HEAP_TYPE_UPLOAD);
  uint8_t* mapped = nullptr;
  upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
  const size_t row = size_t(fp.Footprint.Width) * texel_bytes;
  for (UINT y = 0; y < rows; ++y)
    memcpy(mapped + fp.Offset + y * fp.Footprint.RowPitch, static_cast<const uint8_t*>(texels) + y * row, row);
  upload->Unmap(0, nullptr);
  if (before != D3D12_RESOURCE_STATE_COPY_DEST)
    Transition(g.list.Get(), texture, before, D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  dst.SubresourceIndex = sub;
  D3D12_TEXTURE_COPY_LOCATION src = {upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  src.PlacedFootprint = fp;
  g.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  if (after != D3D12_RESOURCE_STATE_COPY_DEST) Transition(g.list.Get(), texture, D3D12_RESOURCE_STATE_COPY_DEST, after);
  g.Submit();  // keeps the upload buffer alive until the copy ran
}
// A 32-bit-per-texel texture created in COPY_DEST, left in `after`.
inline void Upload(Gpu& g, ID3D12Resource* texture, const std::vector<uint32_t>& texels, D3D12_RESOURCE_STATES after) {
  Upload(g, texture, texels.data(), 4, D3D12_RESOURCE_STATE_COPY_DEST, after);
}

// Reads a texture back (its state before and after: `state`). One Texel per pixel, without the GPU's row padding.
template <typename Texel = uint32_t>
inline std::vector<Texel> ReadBack(Gpu& g, ID3D12Resource* texture, D3D12_RESOURCE_STATES state) {
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
  UINT rows;
  UINT64 row_size, total;
  g.device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &rows, &row_size, &total);
  if (row_size != desc.Width * sizeof(Texel) || rows != desc.Height) {
    printf("unexpected texel size or row count in texture readback\n");
    exit(2);
  }
  ComPtr<ID3D12Resource> readback = Buffer(g.device.Get(), total, D3D12_HEAP_TYPE_READBACK);
  Transition(g.list.Get(), texture, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
  D3D12_TEXTURE_COPY_LOCATION src = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  src.SubresourceIndex = 0;
  D3D12_TEXTURE_COPY_LOCATION dst = {readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  dst.PlacedFootprint = fp;
  g.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  Transition(g.list.Get(), texture, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
  g.Submit();
  std::vector<Texel> texels(size_t(desc.Width) * desc.Height);
  uint8_t* mapped = nullptr;
  readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
  for (UINT y = 0; y < rows; ++y)
    memcpy(texels.data() + size_t(y) * desc.Width, mapped + fp.Offset + y * fp.Footprint.RowPitch, row_size);
  readback->Unmap(0, nullptr);
  return texels;
}

// R11G11B10_FLOAT: 5 exponent bits (bias 15) and 6 or 5 mantissa bits, no sign.
inline float SmallFloat(uint32_t bits, int mantissa_bits) {
  const uint32_t exponent = bits >> mantissa_bits, mantissa = bits & ((1u << mantissa_bits) - 1);
  const float m = float(mantissa) / float(1u << mantissa_bits);
  if (exponent == 0) return std::ldexp(m, -14);
  if (exponent == 31) return mantissa != 0 ? NAN : INFINITY;
  return std::ldexp(1.0f + m, int(exponent) - 15);
}
inline void Unpack11_11_10(uint32_t v, float out[3]) {
  out[0] = SmallFloat(v & 0x7FF, 6);
  out[1] = SmallFloat((v >> 11) & 0x7FF, 6);
  out[2] = SmallFloat((v >> 22) & 0x3FF, 5);
}
// The nearest value (0 for a negative or NaN, the largest finite one past it).
inline uint32_t SmallFloatBits(float v, int mantissa_bits) {
  if (!(v > 0.0f)) return 0;
  const uint32_t largest = (30u << mantissa_bits) | ((1u << mantissa_bits) - 1);
  int e = 0;
  const float m = std::frexp(v, &e);  // v = m 2^e, m in [0.5, 1)
  const int exponent = e - 1 + 15;
  if (exponent >= 31) return largest;
  if (exponent <= 0)  // below the smallest normal: v = f 2^-14 / 2^mantissa_bits (rounding up to it is its bits)
    return std::min(uint32_t(std::lround(std::ldexp(v, 14 + mantissa_bits))), 1u << mantissa_bits);
  const uint32_t f = uint32_t(std::lround((m * 2.0f - 1.0f) * float(1u << mantissa_bits)));
  return std::min((uint32_t(exponent) << mantissa_bits) + f, largest);  // f's carry moves the exponent on
}
inline uint32_t Pack11_11_10(const float rgb[3]) {
  return SmallFloatBits(rgb[0], 6) | SmallFloatBits(rgb[1], 6) << 11 | SmallFloatBits(rgb[2], 5) << 22;
}

inline float HalfToFloat(uint16_t h) {
  const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 31, mantissa = h & 1023;
  float value;
  if (exponent == 0) value = std::ldexp(float(mantissa), -24);
  else if (exponent == 31) value = mantissa == 0 ? INFINITY : NAN;
  else value = std::ldexp(float(mantissa | 1024), int(exponent) - 25);
  return sign != 0 ? -value : value;
}

// The game's folders NGX searches: its DLSS plugin's (nvngx_dlss.dll; the only one the game passes) and its Streamline
// plugin's (the game's own nvngx_dlssd.dll), from its Win64 folder.
struct GameFolders {
  fs::path dlss, streamline;
  explicit GameFolders(const fs::path& win64) {
    const fs::path game = fs::weakly_canonical(win64 / ".." / ".." / "..");
    dlss = game / "Engine" / "Plugins" / "DLSSSubset" / "Binaries" / "ThirdParty" / "Win64";
    streamline = game / "Engine" / "Plugins" / "StreamlineSubset" / "Binaries" / "ThirdParty" / "Win64";
  }
};

// NGX initialised as the game initialises it, with the first `count` of the DLSS and Streamline folders on its search
// path, NGX's logs in `scratch`.
inline NVSDK_NGX_Result InitNgx(Gpu& g, const GameFolders& folders, unsigned count, const fs::path& scratch) {
  static std::wstring dlss_path, streamline_path;
  static const wchar_t* paths[2];
  dlss_path = folders.dlss.wstring();
  streamline_path = folders.streamline.wstring();
  paths[0] = dlss_path.c_str();
  paths[1] = streamline_path.c_str();
  NVSDK_NGX_FeatureCommonInfo info = {};
  info.PathListInfo.Path = paths;
  info.PathListInfo.Length = count;
  info.LoggingInfo.LoggingCallback = OnNgxLog;
  info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
  return NVSDK_NGX_D3D12_Init_with_ProjectID("7d3c1e5a-2b4f-4c8e-9a61-f0e2d4b8c917", NVSDK_NGX_ENGINE_TYPE_CUSTOM,
                                             "1.0", scratch.c_str(), g.device.Get(), &info);
}

inline bool RrAvailable() {
  NVSDK_NGX_Parameter* caps = nullptr;
  int available = 0;
  if (NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_GetCapabilityParameters(&caps)) && caps != nullptr) {
    NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available);
    NVSDK_NGX_D3D12_DestroyParameters(caps);
  }
  return available != 0;
}

// The game's super resolution feature, created with the game's flags (Performance, 1920x1080 -> 3840x2160), and its
// parameter block with the game's per-evaluation values that do not change (the inputs' scales, size, exposure);
// the caller sets the resources and the jitter. Null when the creation failed.
inline NVSDK_NGX_Parameter* GameFeature(Gpu& g, NVSDK_NGX_Handle** feature) {
  NVSDK_NGX_Parameter* params = nullptr;
  NVSDK_NGX_D3D12_AllocateParameters(&params);
  NVSDK_NGX_DLSS_Create_Params create = {};
  create.Feature.InWidth = kW;
  create.Feature.InHeight = kH;
  create.Feature.InTargetWidth = kOutW;
  create.Feature.InTargetHeight = kOutH;
  create.Feature.InPerfQualityValue = NVSDK_NGX_PerfQuality_Value_MaxPerf;
  create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                NVSDK_NGX_DLSS_Feature_Flags_DepthInverted | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
  const NVSDK_NGX_Result result = NGX_D3D12_CREATE_DLSS_EXT(g.list.Get(), 1, 1, feature, params, &create);
  g.Submit();
  if (NVSDK_NGX_FAILED(result)) {
    NVSDK_NGX_D3D12_DestroyParameters(params);
    return nullptr;
  }
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_MV_Scale_X, float(kW));
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_MV_Scale_Y, float(kH));
  NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_Reset, 0);
  NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, kW);
  NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, kH);
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.0f);
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, 16.7f);
  return params;
}

}  // namespace rrtest
