// SPDX-License-Identifier: MIT

#include "dlss_fg.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "kFgExtractUIAlpha.h"

namespace npcmotion::dlss_fg {
namespace {

using Microsoft::WRL::ComPtr;

// Minimal ABI-exact Streamline 2.8–2.14+ definitions (from NVIDIA-RTX/Streamline include/sl_struct.h,
// sl_core_types.h, sl_consts.h, sl_dlss_g.h). Kept self-contained so no Streamline SDK download is needed.
namespace sl {

struct StructType {
  uint32_t data1;
  uint16_t data2;
  uint16_t data3;
  uint8_t data4[8];
};

struct BaseStructure {
  BaseStructure* next{};
  StructType structType{};
  size_t structVersion{};
};

constexpr uint32_t kStructVersion1 = 1;
constexpr uint32_t kStructVersion2 = 2;
constexpr uint32_t kStructVersion3 = 3;
constexpr uint32_t kStructVersion4 = 4;
constexpr uint32_t kStructVersion5 = 5;

constexpr StructType kResourceGuid = {0x3a9d70cf, 0x2418, 0x4b72, {0x83, 0x91, 0x13, 0xf8, 0x72, 0x1c, 0x72, 0x61}};
constexpr StructType kResourceTagGuid = {0x4c6a5aad, 0xb445, 0x496c, {0x87, 0xff, 0x1a, 0xf3, 0x84, 0x5b, 0xe6, 0x53}};

enum Boolean : char { eFalse = 0, eTrue = 1, eInvalid = 2 };
enum class Result : uint32_t { eOk = 0 };

using Feature = uint32_t;
constexpr Feature kFeatureDLSS_G = 1000;

using BufferType = uint32_t;
constexpr BufferType kBufferTypeDepth = 0;
constexpr BufferType kBufferTypeMotionVectors = 1;
constexpr BufferType kBufferTypeHUDLessColor = 2;
constexpr BufferType kBufferTypeScalingInputColor = 3;
constexpr BufferType kBufferTypeScalingOutputColor = 4;
constexpr BufferType kBufferTypeUIColorAndAlpha = 23;
constexpr BufferType kBufferTypeBackbuffer = 53;
constexpr BufferType kBufferTypeUIAlpha = 69;

enum class ResourceType : char {
  eTex2d = 0,
  eBuffer,
  eCommandQueue,
  eCommandBuffer,
  eCommandPool,
  eFence,
  eSwapchain,
  eHostFence,
  eUnknown,
  eCount
};

enum ResourceLifecycle : uint32_t { eOnlyValidNow = 0, eValidUntilPresent = 1, eValidUntilEvaluate = 2 };

struct Extent {
  uint32_t top{};
  uint32_t left{};
  uint32_t width{};
  uint32_t height{};
};

struct Resource : public BaseStructure {
  ResourceType type = ResourceType::eTex2d;
  void* native{};
  void* memory{};
  void* view{};
  uint32_t state = ~0u;
  uint32_t width{};
  uint32_t height{};
  uint32_t nativeFormat{};
  uint32_t mipLevels{};
  uint32_t arrayLayers{};
  uint64_t gpuVirtualAddress{};
  uint32_t flags{};
  uint32_t usage{};
  uint16_t internalFlags{};
  uint16_t reserved{};
};

struct ResourceTag : public BaseStructure {
  Resource* resource{};
  BufferType type{};
  ResourceLifecycle lifecycle{};
  Extent extent{};
};

struct ViewportHandle : public BaseStructure {
  uint32_t value = ~0u;
};

struct FrameToken : public BaseStructure {
  // Opaque; only passed through.
};

enum class DLSSGMode : uint32_t { eOff = 0, eOn = 1, eAuto = 2, eDynamic = 3, eCount = 4 };
enum class DLSSGQueueParallelismMode : uint32_t { eBlockPresentingClientQueue = 0, eBlockNoClientQueues = 1 };

struct DLSSGOptions : public BaseStructure {
  DLSSGMode mode = DLSSGMode::eOff;
  uint32_t numFramesToGenerate = 1;
  uint32_t flags{};
  uint32_t dynamicResWidth{};
  uint32_t dynamicResHeight{};
  uint32_t numBackBuffers{};
  uint32_t mvecDepthWidth{};
  uint32_t mvecDepthHeight{};
  uint32_t colorWidth{};
  uint32_t colorHeight{};
  uint32_t colorBufferFormat{};
  uint32_t mvecBufferFormat{};
  uint32_t depthBufferFormat{};
  uint32_t hudLessBufferFormat{};
  uint32_t uiBufferFormat{};
  void* onErrorCallback{};
  // kStructVersion2
  Boolean bReserved15 = eInvalid;
  // kStructVersion3
  DLSSGQueueParallelismMode queueParallelismMode{};
  // kStructVersion4
  Boolean enableUserInterfaceRecomposition = Boolean::eFalse;
  // kStructVersion5
  float dynamicTargetFrameRate{};
};

constexpr size_t kOptionsSizeV1 = offsetof(DLSSGOptions, bReserved15);
constexpr size_t kOptionsSizeV2 = offsetof(DLSSGOptions, queueParallelismMode);
constexpr size_t kOptionsSizeV3 = offsetof(DLSSGOptions, enableUserInterfaceRecomposition);
constexpr size_t kOptionsSizeV4 = offsetof(DLSSGOptions, dynamicTargetFrameRate);
constexpr size_t kOptionsSizeV5 = sizeof(DLSSGOptions);
// x64 layout verified against the Streamline 2.14.16 headers, including Resource's trailing fields.
static_assert(sizeof(Resource) == 112 && offsetof(Resource, native) == 40 && offsetof(Resource, internalFlags) == 104);
static_assert(sizeof(ResourceTag) == 64 && offsetof(ResourceTag, extent) == 48);
static_assert(kOptionsSizeV1 == 104 && kOptionsSizeV2 == 108 && kOptionsSizeV3 == 112 && kOptionsSizeV4 == 116 &&
              kOptionsSizeV5 == 120);

using PFun_slSetTag = Result (*)(const ViewportHandle&, const ResourceTag*, uint32_t, void*);
using PFun_slSetTagForFrame = Result (*)(const FrameToken&, const ViewportHandle&, const ResourceTag*, uint32_t, void*);
using PFun_slGetFeatureFunction = Result (*)(Feature, const char*, void*&);
using PFun_slDLSSGSetOptions = Result (*)(const ViewportHandle&, const DLSSGOptions&);

}  // namespace sl

LogFn g_logger = nullptr;
BeginDispatchFn g_begin_dispatch = nullptr;
EndDispatchFn g_end_dispatch = nullptr;
std::atomic<bool> g_preset_b{true};
std::atomic<bool> g_hdr_ui_alpha{true};
std::atomic<bool> g_log_tags{false};
std::atomic<bool> g_installed{false};
std::atomic<uint64_t> g_frame{0};

sl::PFun_slSetTag g_orig_set_tag = nullptr;
sl::PFun_slSetTagForFrame g_orig_set_tag_for_frame = nullptr;
sl::PFun_slGetFeatureFunction g_orig_get_feature_fn = nullptr;
sl::PFun_slDLSSGSetOptions g_orig_dlssg_set_options = nullptr;

// Loaded DLL versions (major, minor, build, rev).
struct DllVer {
  uint16_t major = 0, minor = 0, build = 0, rev = 0;
  bool valid = false;
  std::string Text() const {
    if (!valid) return "not loaded";
    char buf[48];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u", major, minor, build, rev);
    return buf;
  }
  bool AtLeast(uint16_t maj, uint16_t min) const { return valid && (major > maj || (major == maj && minor >= min)); }
};

DllVer g_ver_interposer, g_ver_dlss_g, g_ver_nvngx_dlssg;
std::atomic<bool> g_uir_supported{false}, g_missing_versions{true};

// Observed runtime state (for status string and change-driven logging).
std::mutex g_state_mutex;
uint32_t g_seen_tag_mask = 0;
uint32_t g_last_mode = 0;
uint32_t g_last_num_gen = 0;
size_t g_last_opt_ver = 0;
std::atomic<bool> g_last_uir_sent{false};
bool g_last_uir_rejected = false;
bool g_seen_options = false;
bool g_ui_alpha_injected = false;
uint64_t g_ui_alpha_dispatches = 0;
uint64_t g_tag_log_budget = 40;
uint64_t g_opt_log_budget = 20;
uint64_t g_sdr_log_budget = 30;
std::string g_hook_summary = "waiting for Streamline";

// Latest Slate UI SDR render target (CompositeSDRTexture: full-res B8G8R8A8_TYPELESS with 8-bit alpha)
// tracked per-frame from ClearRenderTargetView + Barrier callbacks.
std::atomic<void*> g_ui_sdr_res{nullptr};
std::atomic<uint32_t> g_ui_sdr_width{0};
std::atomic<uint32_t> g_ui_sdr_height{0};
std::atomic<uint32_t> g_ui_sdr_fmt{0};
std::atomic<uint32_t> g_ui_sdr_state{D3D12_RESOURCE_STATE_RENDER_TARGET};
std::atomic<uint32_t> g_ui_sdr_invert_alpha{0};
std::atomic<uint64_t> g_ui_sdr_frame{0};
std::atomic<uint32_t> g_output_width{0};
std::atomic<uint32_t> g_output_height{0};

// GPU resources for extracting 8-bit R8_UNORM UIAlpha from CompositeSDRTexture (4-deep ring for 2x-4x FG frames in
// flight).
constexpr uint32_t kUiAlphaRingSize = 4;
struct UiAlphaPass {
  std::mutex mutex;
  ID3D12Device* device = nullptr;  // non-owning identity check
  ComPtr<ID3D12RootSignature> root_sig;
  ComPtr<ID3D12PipelineState> pso;
  ComPtr<ID3D12DescriptorHeap> heap;  // kUiAlphaRingSize * 2 (SRV + UAV per slot)
  uint32_t desc_inc = 0;
  ComPtr<ID3D12Resource> ring[kUiAlphaRingSize];
  D3D12_RESOURCE_STATES ring_state[kUiAlphaRingSize] = {};
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t slot = 0;
  bool failed = false;

  void Reset() {
    for (auto& r : ring) r.Reset();
    heap.Reset();
    pso.Reset();
    root_sig.Reset();
    device = nullptr;
    width = height = 0;
    failed = false;
  }

  bool Ensure(ID3D12Device* dev, uint32_t w, uint32_t h) {
    if (failed && device == dev && width == w && height == h) return false;
    if (device == dev && width == w && height == h && pso && ring[0]) return true;
    Reset();
    device = dev;
    width = w;
    height = h;

    // Root signature: [0] 4 root constants (b0), [1] descriptor table (SRV t0, UAV u0).
    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 1;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = 1;

    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 4};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {2, ranges};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc = {};
    rs_desc.NumParameters = 2;
    rs_desc.pParameters = params;

    ComPtr<ID3DBlob> sig_blob, err_blob;
    if (FAILED(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob)) ||
        FAILED(dev->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(),
                                        IID_PPV_ARGS(&root_sig)))) {
      failed = true;
      return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root_sig.Get();
    pso_desc.CS = {kFgExtractUIAlpha, sizeof(kFgExtractUIAlpha)};
    if (FAILED(dev->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso)))) {
      failed = true;
      return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kUiAlphaRingSize * 2;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
      failed = true;
      return false;
    }
    desc_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    for (uint32_t i = 0; i < kUiAlphaRingSize; ++i) {
      if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&ring[i])))) {
        failed = true;
        return false;
      }
      ring_state[i] = D3D12_RESOURCE_STATE_COMMON;

      D3D12_CPU_DESCRIPTOR_HANDLE uav_cpu = heap->GetCPUDescriptorHandleForHeapStart();
      uav_cpu.ptr += static_cast<SIZE_T>(i * 2 + 1) * desc_inc;
      D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
      uav.Format = DXGI_FORMAT_R8_UNORM;
      uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      dev->CreateUnorderedAccessView(ring[i].Get(), nullptr, &uav, uav_cpu);
    }
    return true;
  }

  ID3D12Resource* Dispatch(ID3D12GraphicsCommandList* cmd_in, ID3D12Resource* ui_sdr, DXGI_FORMAT sdr_fmt,
                           D3D12_RESOURCE_STATES sdr_state, uint32_t w, uint32_t h, uint32_t invert_alpha) {
    std::lock_guard lock(mutex);
    ComPtr<ID3D12GraphicsCommandList> held;
    if (g_begin_dispatch) held.Attach(static_cast<ID3D12GraphicsCommandList*>(g_begin_dispatch(cmd_in)));
    auto* cmd = g_begin_dispatch ? held.Get() : cmd_in;
    struct Guard {
      void* in_ptr;
      void* raw_ptr;
      bool ran = false;
      ~Guard() {
        if (g_end_dispatch) g_end_dispatch(in_ptr, ran ? raw_ptr : nullptr);
      }
    } guard{cmd_in, cmd, false};
    if (!cmd) return nullptr;
    ComPtr<ID3D12Device> dev;
    if (FAILED(cmd->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return nullptr;
    if (!Ensure(dev.Get(), w, h)) return nullptr;

    const uint32_t idx = slot;
    slot = (slot + 1) % kUiAlphaRingSize;
    ID3D12Resource* dst = ring[idx].Get();

    // Create SRV for this frame's CompositeSDRTexture in slot idx*2.
    DXGI_FORMAT srv_fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (sdr_fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS || sdr_fmt == DXGI_FORMAT_R8G8B8A8_UNORM ||
        sdr_fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
      srv_fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu = heap->GetCPUDescriptorHandleForHeapStart();
    srv_cpu.ptr += static_cast<SIZE_T>(idx * 2) * desc_inc;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = srv_fmt;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(ui_sdr, &srv, srv_cpu);

    // Transition src -> NON_PIXEL_SHADER_RESOURCE (if needed) and dst -> UNORDERED_ACCESS.
    D3D12_RESOURCE_BARRIER pre[2] = {};
    uint32_t pre_n = 0;
    const bool transition_src = (sdr_state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
                                ((sdr_state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0);
    if (transition_src) {
      pre[pre_n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      pre[pre_n].Transition = {ui_sdr, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, sdr_state,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
      ++pre_n;
    }
    if (ring_state[idx] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
      pre[pre_n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      pre[pre_n].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, ring_state[idx],
                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
      ++pre_n;
    }
    if (pre_n > 0) cmd->ResourceBarrier(pre_n, pre);

    ID3D12DescriptorHeap* heaps[1] = {heap.Get()};
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(root_sig.Get());
    cmd->SetPipelineState(pso.Get());
    const uint32_t constants[4] = {w, h, invert_alpha, 0u};
    cmd->SetComputeRoot32BitConstants(0, 4, constants, 0);
    D3D12_GPU_DESCRIPTOR_HANDLE table_gpu = heap->GetGPUDescriptorHandleForHeapStart();
    table_gpu.ptr += static_cast<UINT64>(idx * 2) * desc_inc;
    cmd->SetComputeRootDescriptorTable(1, table_gpu);
    cmd->Dispatch((w + 7) / 8, (h + 7) / 8, 1);

    // Transition dst -> NON_PIXEL_SHADER_RESOURCE for Streamline, and restore src to its original state.
    D3D12_RESOURCE_BARRIER post[2] = {};
    uint32_t post_n = 0;
    post[post_n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    post[post_n].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    ++post_n;
    if (transition_src) {
      post[post_n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      post[post_n].Transition = {ui_sdr, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, sdr_state};
      ++post_n;
    }
    cmd->ResourceBarrier(post_n, post);
    ring_state[idx] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    guard.ran = true;
    return dst;
  }
} g_ui_alpha_pass;

void Log(int level, const std::string& msg) {
  if (g_logger) g_logger(level, ("[DLSS-FG] " + msg).c_str());
}

DllVer QueryModuleVersion(const wchar_t* module_name) {
  DllVer out;
  HMODULE mod = GetModuleHandleW(module_name);
  if (!mod) return out;
  wchar_t path[MAX_PATH] = {};
  if (GetModuleFileNameW(mod, path, MAX_PATH) == 0) return out;
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(path, &handle);
  if (size == 0) return out;
  std::string buf(size, '\0');
  if (!GetFileVersionInfoW(path, 0, size, buf.data())) return out;
  VS_FIXEDFILEINFO* fi = nullptr;
  UINT len = 0;
  if (VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) && fi && len >= sizeof(VS_FIXEDFILEINFO)) {
    out.major = HIWORD(fi->dwFileVersionMS);
    out.minor = LOWORD(fi->dwFileVersionMS);
    out.build = HIWORD(fi->dwFileVersionLS);
    out.rev = LOWORD(fi->dwFileVersionLS);
    out.valid = true;
  }
  return out;
}

// Streamline can load the DLSS-G libraries after the first Present. Avoid querying file
// metadata in the tag callbacks. Only retry while a version is still unknown.
void RefreshVersions() {
  DllVer interposer, plugin, runtime;
  {
    std::lock_guard lock(g_state_mutex);
    interposer = g_ver_interposer;
    plugin = g_ver_dlss_g;
    runtime = g_ver_nvngx_dlssg;
  }
  if (!interposer.valid) interposer = QueryModuleVersion(L"sl.interposer.dll");
  if (!plugin.valid) plugin = QueryModuleVersion(L"sl.dlss_g.dll");
  if (!runtime.valid) runtime = QueryModuleVersion(L"nvngx_dlssg.dll");
  std::lock_guard lock(g_state_mutex);
  g_ver_interposer = interposer;
  g_ver_dlss_g = plugin;
  g_ver_nvngx_dlssg = runtime;
  g_uir_supported = interposer.AtLeast(2, 11) && plugin.AtLeast(2, 11) && runtime.AtLeast(310, 5);
  g_missing_versions = !interposer.valid || !runtime.valid || !plugin.valid;
}

const char* BufferTypeName(sl::BufferType t) {
  switch (t) {
    case sl::kBufferTypeDepth:
      return "Depth";
    case sl::kBufferTypeMotionVectors:
      return "MotionVectors";
    case sl::kBufferTypeHUDLessColor:
      return "HUDLessColor";
    case sl::kBufferTypeScalingInputColor:
      return "ScalingInput";
    case sl::kBufferTypeScalingOutputColor:
      return "ScalingOutput";
    case sl::kBufferTypeUIColorAndAlpha:
      return "UIColorAndAlpha";
    case sl::kBufferTypeBackbuffer:
      return "Backbuffer";
    case sl::kBufferTypeUIAlpha:
      return "UIAlpha";
    default:
      return "Other";
  }
}

const char* LifecycleName(sl::ResourceLifecycle l) {
  switch (l) {
    case sl::eOnlyValidNow:
      return "OnlyValidNow";
    case sl::eValidUntilPresent:
      return "ValidUntilPresent";
    case sl::eValidUntilEvaluate:
      return "ValidUntilEvaluate";
    default:
      return "?";
  }
}

bool Is8BitRgbaFormat(DXGI_FORMAT fmt) {
  switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      return true;
    default:
      return false;
  }
}

void RecordTags(const char* api_name, const sl::ResourceTag* tags, uint32_t num_tags, void* cmd_buf) {
  if (!tags || num_tags == 0) return;
  uint32_t new_bits = 0;
  for (uint32_t i = 0; i < num_tags; ++i) {
    switch (tags[i].type) {
      case sl::kBufferTypeDepth:
        new_bits |= 1u << 0;
        break;
      case sl::kBufferTypeMotionVectors:
        new_bits |= 1u << 1;
        break;
      case sl::kBufferTypeHUDLessColor:
        new_bits |= 1u << 2;
        break;
      case sl::kBufferTypeUIColorAndAlpha:
        new_bits |= 1u << 3;
        break;
      case sl::kBufferTypeUIAlpha:
        new_bits |= 1u << 4;
        break;
      case sl::kBufferTypeBackbuffer:
        new_bits |= 1u << 5;
        break;
      default:
        break;
    }
    if ((tags[i].type == sl::kBufferTypeHUDLessColor || tags[i].type == sl::kBufferTypeUIColorAndAlpha) &&
        tags[i].resource && tags[i].resource->native && tags[i].resource->type == sl::ResourceType::eTex2d) {
      D3D12_RESOURCE_DESC d = static_cast<ID3D12Resource*>(tags[i].resource->native)->GetDesc();
      g_output_width = static_cast<uint32_t>(d.Width);
      g_output_height = d.Height;
    }
  }
  bool should_log = false;
  {
    std::lock_guard lock(g_state_mutex);
    const bool added = (new_bits & ~g_seen_tag_mask) != 0;
    g_seen_tag_mask |= new_bits;
    if (added || (g_log_tags.load() && g_tag_log_budget > 0)) {
      should_log = true;
      if (g_tag_log_budget > 0) --g_tag_log_budget;
    }
  }
  if (!should_log) return;

  for (uint32_t i = 0; i < num_tags; ++i) {
    const sl::ResourceTag& t = tags[i];
    const sl::Resource* r = t.resource;
    uint32_t w = 0, h = 0, fmt = 0;
    void* native = nullptr;
    uint32_t state = 0;
    if (r) {
      native = r->native;
      state = r->state;
      w = r->width;
      h = r->height;
      fmt = r->nativeFormat;
      if (native && r->type == sl::ResourceType::eTex2d) {
        auto* d3d = static_cast<ID3D12Resource*>(native);
        D3D12_RESOURCE_DESC desc = d3d->GetDesc();
        w = static_cast<uint32_t>(desc.Width);
        h = desc.Height;
        fmt = static_cast<uint32_t>(desc.Format);
      }
    }
    char line[320];
    snprintf(line, sizeof(line),
             "%s[%u/%u] frame=%llu type=%s(%u) life=%s res=%p %ux%u fmt=%u state=0x%x ext=(%u,%u %ux%u) cmd=%p",
             api_name, i + 1, num_tags, static_cast<unsigned long long>(g_frame.load()), BufferTypeName(t.type), t.type,
             LifecycleName(t.lifecycle), native, w, h, fmt, state, t.extent.left, t.extent.top, t.extent.width,
             t.extent.height, cmd_buf);
    Log(0, line);
  }
}

// When HDR mode tags UIColorAndAlpha as R10G10B10A2_UNORM (only 2 bits of alpha), optionally extract full 8-bit alpha
// from FF7 Rebirth's Slate CompositeSDRTexture into our R8_UNORM ring and tag kBufferTypeUIAlpha (69).
void ClearUIAlphaTagIfActive(const sl::ViewportHandle& vp, void* cmd_buf) {
  bool was_active = false;
  {
    std::lock_guard lock(g_state_mutex);
    was_active = g_ui_alpha_injected;
    g_ui_alpha_injected = false;
  }
  if (!was_active || !g_orig_set_tag) return;
  sl::ResourceTag null_tag{};
  null_tag.structType = sl::kResourceTagGuid;
  null_tag.structVersion = sl::kStructVersion1;
  null_tag.resource = nullptr;
  null_tag.type = sl::kBufferTypeUIAlpha;
  null_tag.lifecycle = sl::eValidUntilPresent;
  g_orig_set_tag(vp, &null_tag, 1, cmd_buf);
}

void MaybeInject8BitUIAlpha(const sl::ViewportHandle& vp, const sl::ResourceTag* tags, uint32_t num_tags,
                            void* cmd_buf) {
  if (!tags) return;
  const bool want_alpha =
      g_preset_b.load() && g_hdr_ui_alpha.load() && g_uir_supported.load() && g_last_uir_sent.load();
  if (!want_alpha) {
    ClearUIAlphaTagIfActive(vp, cmd_buf);
    return;
  }
  for (uint32_t i = 0; i < num_tags; ++i) {
    const sl::ResourceTag& t = tags[i];
    if (t.type != sl::kBufferTypeUIColorAndAlpha) continue;
    // If the game clears UIColorAndAlpha (menus, pause, loading), clear our UIAlpha tag too!
    if (!t.resource || !t.resource->native || t.resource->type != sl::ResourceType::eTex2d || !cmd_buf) {
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      continue;
    }
    auto* ui_tex = static_cast<ID3D12Resource*>(t.resource->native);
    const D3D12_RESOURCE_DESC ui_desc = ui_tex->GetDesc();
    if (ui_desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM) {
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      continue;
    }

    // Require CompositeSDRTexture seen lately with matching full-res dimensions: in this frame, whose recording up to
    // six presents may interrupt (as many as frame generation shows for a frame at the most).
    auto* ui_sdr = static_cast<ID3D12Resource*>(g_ui_sdr_res.load());
    const uint32_t sw = g_ui_sdr_width.load();
    const uint32_t sh = g_ui_sdr_height.load();
    const uint64_t sdr_frame = g_ui_sdr_frame.load();
    const uint64_t cur_frame = g_frame.load();
    if (!ui_sdr || sw != static_cast<uint32_t>(ui_desc.Width) || sh != ui_desc.Height || cur_frame > sdr_frame + 6) {
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      continue;
    }

    const auto sdr_fmt = static_cast<DXGI_FORMAT>(g_ui_sdr_fmt.load());
    const auto sdr_state = static_cast<D3D12_RESOURCE_STATES>(g_ui_sdr_state.load());
    const uint32_t invert = g_ui_sdr_invert_alpha.load();
    auto* cmd = static_cast<ID3D12GraphicsCommandList*>(cmd_buf);
    ID3D12Resource* alpha_tex = g_ui_alpha_pass.Dispatch(cmd, ui_sdr, sdr_fmt, sdr_state, sw, sh, invert);
    if (!alpha_tex) {
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      continue;
    }

    sl::Resource alpha_res{};
    alpha_res.structType = sl::kResourceGuid;
    alpha_res.structVersion = sl::kStructVersion1;
    alpha_res.type = sl::ResourceType::eTex2d;
    alpha_res.native = alpha_tex;
    alpha_res.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    alpha_res.width = sw;
    alpha_res.height = sh;
    alpha_res.nativeFormat = DXGI_FORMAT_R8_UNORM;
    alpha_res.mipLevels = 1;
    alpha_res.arrayLayers = 1;

    sl::ResourceTag alpha_tag{};
    alpha_tag.structType = sl::kResourceTagGuid;
    alpha_tag.structVersion = sl::kStructVersion1;
    alpha_tag.resource = &alpha_res;
    alpha_tag.type = sl::kBufferTypeUIAlpha;
    alpha_tag.lifecycle = sl::eValidUntilPresent;
    alpha_tag.extent = t.extent;

    if (g_orig_set_tag(vp, &alpha_tag, 1, cmd_buf) != sl::Result::eOk) {
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      static std::atomic<bool> warned{false};
      if (!warned.exchange(true)) Log(1, "The runtime rejected the 8-bit HDR UI alpha tag.");
      continue;
    }

    bool log_first = false;
    {
      std::lock_guard lock(g_state_mutex);
      log_first = !g_ui_alpha_injected;
      g_ui_alpha_injected = true;
      g_seen_tag_mask |= (1u << 4);
      ++g_ui_alpha_dispatches;
    }
    if (log_first) {
      char msg[240];
      snprintf(msg, sizeof(msg),
               "HDR 8-bit UIAlpha(69) tag accepted: extracting %ux%u R8_UNORM from CompositeSDRTexture (fmt=%u "
               "state=0x%x invert=%u)",
               sw, sh, static_cast<uint32_t>(sdr_fmt), static_cast<uint32_t>(sdr_state), invert);
      Log(0, msg);
    }
  }
}

sl::Result SetTagHook(const sl::ViewportHandle& vp, const sl::ResourceTag* tags, uint32_t num_tags, void* cmd_buf) {
  RecordTags("slSetTag", tags, num_tags, cmd_buf);
  const sl::Result r = g_orig_set_tag(vp, tags, num_tags, cmd_buf);
  if (r == sl::Result::eOk) MaybeInject8BitUIAlpha(vp, tags, num_tags, cmd_buf);
  return r;
}

sl::Result SetTagForFrameHook(const sl::FrameToken& frame, const sl::ViewportHandle& vp, const sl::ResourceTag* tags,
                              uint32_t num_tags, void* cmd_buf) {
  RecordTags("slSetTagForFrame", tags, num_tags, cmd_buf);
  return g_orig_set_tag_for_frame(frame, vp, tags, num_tags, cmd_buf);
}

sl::Result DLSSGSetOptionsHook(const sl::ViewportHandle& vp, const sl::DLSSGOptions& in_opt) {
  const bool want_preset_b = g_preset_b.load();
  // Never truncate a future options structure or alter a version we cannot interpret.
  if (in_opt.structVersion < sl::kStructVersion1 || in_opt.structVersion > sl::kStructVersion5) {
    g_last_uir_sent = false;
    return g_orig_dlssg_set_options(vp, in_opt);
  }

  sl::DLSSGOptions opt{};
  size_t copy_bytes = sl::kOptionsSizeV1;
  if (in_opt.structVersion >= sl::kStructVersion5) copy_bytes = sl::kOptionsSizeV5;
  else if (in_opt.structVersion >= sl::kStructVersion4) copy_bytes = sl::kOptionsSizeV4;
  else if (in_opt.structVersion >= sl::kStructVersion3) copy_bytes = sl::kOptionsSizeV3;
  else if (in_opt.structVersion >= sl::kStructVersion2) copy_bytes = sl::kOptionsSizeV2;
  std::memcpy(&opt, &in_opt, copy_bytes);

  const bool modify = want_preset_b && g_uir_supported.load() && opt.mode != sl::DLSSGMode::eOff;
  if (modify) {
    if (opt.structVersion < sl::kStructVersion4) opt.structVersion = sl::kStructVersion4;
    opt.enableUserInterfaceRecomposition = sl::Boolean::eTrue;
    opt.flags |= (1u << 4);  // sl::DLSSGFlags::eEnableFullscreenMenuDetection
  }
  sl::Result result = g_orig_dlssg_set_options(vp, modify ? opt : in_opt);
  const bool rejected = modify && result != sl::Result::eOk;
  if (rejected) {
    // Preserve the game's FG mode if this driver declines the extra options.
    result = g_orig_dlssg_set_options(vp, in_opt);
  }
  const bool uir_enabled = result == sl::Result::eOk && !rejected && opt.mode != sl::DLSSGMode::eOff &&
                           opt.structVersion >= sl::kStructVersion4 &&
                           opt.enableUserInterfaceRecomposition == sl::Boolean::eTrue;

  bool should_log = false;
  {
    std::lock_guard lock(g_state_mutex);
    const bool changed = !g_seen_options || g_last_mode != static_cast<uint32_t>(opt.mode) ||
                         g_last_num_gen != opt.numFramesToGenerate || g_last_opt_ver != in_opt.structVersion ||
                         g_last_uir_sent != uir_enabled || g_last_uir_rejected != rejected;
    g_seen_options = true;
    g_last_mode = static_cast<uint32_t>(opt.mode);
    g_last_num_gen = opt.numFramesToGenerate;
    g_last_opt_ver = in_opt.structVersion;
    g_last_uir_sent = uir_enabled;
    g_last_uir_rejected = rejected;
    if (changed || (g_log_tags.load() && g_opt_log_budget > 0)) {
      should_log = true;
      if (g_opt_log_budget > 0) --g_opt_log_budget;
    }
  }
  if (should_log) {
    char line[320];
    snprintf(line, sizeof(line),
             "slDLSSGSetOptions frame=%llu inVer=%zu->%zu mode=%u numGen=%u flags=0x%x "
             "fmt(color=%u mv=%u depth=%u hudless=%u ui=%u) UIR=%d fallback=%d result=%u",
             static_cast<unsigned long long>(g_frame.load()), in_opt.structVersion, opt.structVersion,
             static_cast<uint32_t>(opt.mode), opt.numFramesToGenerate, opt.flags, opt.colorBufferFormat,
             opt.mvecBufferFormat, opt.depthBufferFormat, opt.hudLessBufferFormat, opt.uiBufferFormat,
             uir_enabled ? 1 : 0, rejected ? 1 : 0, static_cast<uint32_t>(result));
    Log(0, line);
  }

  return result;
}

sl::Result GetFeatureFunctionHook(sl::Feature feature, const char* name, void*& fn) {
  const sl::Result r = g_orig_get_feature_fn(feature, name, fn);
  if (r == sl::Result::eOk && feature == sl::kFeatureDLSS_G && name && std::strcmp(name, "slDLSSGSetOptions") == 0 &&
      fn != nullptr) {
    g_orig_dlssg_set_options = reinterpret_cast<sl::PFun_slDLSSGSetOptions>(fn);
    fn = reinterpret_cast<void*>(&DLSSGSetOptionsHook);
    Log(0, "intercepted slGetFeatureFunction(DLSS_G, slDLSSGSetOptions)");
  }
  return r;
}

int SwapPointers(void* target, void* replacement) {
  if (!target || !replacement || target == replacement) return 0;
  auto* const base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
  const auto* nt =
      reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
  const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
  int swapped = 0;
  for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
    if ((sections[i].Characteristics & IMAGE_SCN_MEM_WRITE) == 0) continue;
    auto** slot = reinterpret_cast<void**>(base + sections[i].VirtualAddress);
    const size_t count = sections[i].Misc.VirtualSize / sizeof(void*);
    for (size_t k = 0; k < count; ++k) {
      if (slot[k] != target) continue;
      InterlockedExchangePointer(&slot[k], replacement);
      ++swapped;
    }
  }
  return swapped;
}

}  // namespace

void SetLogger(LogFn logger) {
  g_logger = logger;
}
void SetDispatchHooks(BeginDispatchFn begin_fn, EndDispatchFn end_fn) {
  g_begin_dispatch = begin_fn;
  g_end_dispatch = end_fn;
}

void Initialize(bool enable_preset_b, bool enable_hdr_ui_alpha, bool log_tags) {
  g_preset_b = enable_preset_b;
  g_hdr_ui_alpha = enable_hdr_ui_alpha;
  g_log_tags = log_tags;
}

void Shutdown() {
  if (g_orig_set_tag) SwapPointers(reinterpret_cast<void*>(&SetTagHook), reinterpret_cast<void*>(g_orig_set_tag));
  if (g_orig_set_tag_for_frame)
    SwapPointers(reinterpret_cast<void*>(&SetTagForFrameHook), reinterpret_cast<void*>(g_orig_set_tag_for_frame));
  if (g_orig_get_feature_fn)
    SwapPointers(reinterpret_cast<void*>(&GetFeatureFunctionHook), reinterpret_cast<void*>(g_orig_get_feature_fn));
  if (g_orig_dlssg_set_options)
    SwapPointers(reinterpret_cast<void*>(&DLSSGSetOptionsHook), reinterpret_cast<void*>(g_orig_dlssg_set_options));
  {
    std::lock_guard lock(g_ui_alpha_pass.mutex);
    g_ui_alpha_pass.Reset();
  }
  g_installed = false;
}

void OnClearRtv(void* d3d12_resource, const float color[4]) {
  if (!d3d12_resource || !color) return;
  // Slate's CompositeSDRTexture stores transmittance (1 - opacity) at full output resolution in 8-bit BGRA/RGBA and is
  // cleared to (0, 0, 0, 1) before Slate draws into it (verified from PS 15533 DXIL: final = ui + scene * ui.a * ...).
  if (color[0] != 0.0f || color[1] != 0.0f || color[2] != 0.0f) return;
  auto* res = static_cast<ID3D12Resource*>(d3d12_resource);
  const D3D12_RESOURCE_DESC desc = res->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !Is8BitRgbaFormat(desc.Format)) return;
  const uint32_t out_w = g_output_width.load();
  const uint32_t out_h = g_output_height.load();
  if (out_w != 0 && (desc.Width != out_w || desc.Height != out_h)) return;
  if (desc.Width < 1280 || desc.Height < 720) return;

  if (g_log_tags.load()) {
    bool do_log = false;
    {
      std::lock_guard lock(g_state_mutex);
      if (g_sdr_log_budget > 0) {
        --g_sdr_log_budget;
        do_log = true;
      }
    }
    if (do_log) {
      char msg[240];
      snprintf(msg, sizeof(msg),
               "ClearRtv 8-bit full-res: frame=%llu tid=%lu res=%p %llux%u fmt=%u rgba=(%.2f,%.2f,%.2f,%.2f)",
               static_cast<unsigned long long>(g_frame.load()), GetCurrentThreadId(), d3d12_resource,
               static_cast<unsigned long long>(desc.Width), desc.Height, static_cast<uint32_t>(desc.Format), color[0],
               color[1], color[2], color[3]);
      Log(0, msg);
    }
  }

  // Require alpha == 1.0 (transmittance clear) so unrelated (0,0,0,0) 8-bit render targets never overwrite
  // CompositeSDRTexture.
  if (color[3] < 0.99f) return;

  g_ui_sdr_res = d3d12_resource;
  g_ui_sdr_width = static_cast<uint32_t>(desc.Width);
  g_ui_sdr_height = desc.Height;
  g_ui_sdr_fmt = static_cast<uint32_t>(desc.Format);
  g_ui_sdr_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  g_ui_sdr_invert_alpha = 1u;
  g_ui_sdr_frame = g_frame.load();
}

void OnBarrier(const void* d3d12_resource, uint32_t old_d3d12_state, uint32_t new_d3d12_state) {
  if (d3d12_resource && d3d12_resource == g_ui_sdr_res.load()) {
    g_ui_sdr_state = new_d3d12_state;
    if (g_log_tags.load()) {
      bool do_log = false;
      {
        std::lock_guard lock(g_state_mutex);
        if (g_sdr_log_budget > 0) {
          --g_sdr_log_budget;
          do_log = true;
        }
      }
      if (do_log) {
        char msg[200];
        snprintf(msg, sizeof(msg), "Barrier CompositeSDR: frame=%llu tid=%lu res=%p 0x%x -> 0x%x",
                 static_cast<unsigned long long>(g_frame.load()), GetCurrentThreadId(), d3d12_resource, old_d3d12_state,
                 new_d3d12_state);
        Log(0, msg);
      }
    }
  }
}

void OnPresent(uint64_t frame) {
  g_frame = frame;
  if (g_installed) {
    if (g_missing_versions.load() && frame % 60 == 0) RefreshVersions();
    return;
  }

  HMODULE sl_mod = GetModuleHandleW(L"sl.interposer.dll");
  if (!sl_mod) return;

  static int tries = 0;
  static uint64_t last_try = 0;
  if (frame - last_try < 60 && last_try != 0) return;
  last_try = frame;
  if (++tries > 30) {
    g_installed = true;
    std::lock_guard lock(g_state_mutex);
    g_hook_summary = "Streamline pointers not found";
    return;
  }

  RefreshVersions();

  auto* const p_set_tag = reinterpret_cast<void*>(GetProcAddress(sl_mod, "slSetTag"));
  auto* const p_set_tag_frame = reinterpret_cast<void*>(GetProcAddress(sl_mod, "slSetTagForFrame"));
  auto* const p_get_feat = reinterpret_cast<void*>(GetProcAddress(sl_mod, "slGetFeatureFunction"));

  int n_tag = 0, n_tag_f = 0, n_feat = 0, n_opt = 0;
  if (p_set_tag) {
    g_orig_set_tag = reinterpret_cast<sl::PFun_slSetTag>(p_set_tag);
    n_tag = SwapPointers(p_set_tag, reinterpret_cast<void*>(&SetTagHook));
  }
  if (p_set_tag_frame) {
    g_orig_set_tag_for_frame = reinterpret_cast<sl::PFun_slSetTagForFrame>(p_set_tag_frame);
    n_tag_f = SwapPointers(p_set_tag_frame, reinterpret_cast<void*>(&SetTagForFrameHook));
  }
  if (p_get_feat) {
    g_orig_get_feature_fn = reinterpret_cast<sl::PFun_slGetFeatureFunction>(p_get_feat);
    n_feat = SwapPointers(p_get_feat, reinterpret_cast<void*>(&GetFeatureFunctionHook));
    void* p_dlssg_opt = nullptr;
    if (g_orig_get_feature_fn(sl::kFeatureDLSS_G, "slDLSSGSetOptions", p_dlssg_opt) == sl::Result::eOk && p_dlssg_opt) {
      g_orig_dlssg_set_options = reinterpret_cast<sl::PFun_slDLSSGSetOptions>(p_dlssg_opt);
      n_opt = SwapPointers(p_dlssg_opt, reinterpret_cast<void*>(&DLSSGSetOptionsHook));
    }
  }

  if (n_tag == 0 && n_tag_f == 0 && n_feat == 0 && n_opt == 0) return;

  char msg[320];
  snprintf(msg, sizeof(msg),
           "hooked at frame %llu: slSetTag=%d slSetTagForFrame=%d slGetFeatureFunction=%d slDLSSGSetOptions=%d | "
           "sl.interposer=%s sl.dlss_g=%s nvngx_dlssg=%s",
           static_cast<unsigned long long>(frame), n_tag, n_tag_f, n_feat, n_opt, g_ver_interposer.Text().c_str(),
           g_ver_dlss_g.Text().c_str(), g_ver_nvngx_dlssg.Text().c_str());
  Log(0, msg);
  {
    std::lock_guard lock(g_state_mutex);
    g_hook_summary = msg;
  }
  g_installed = true;
}

void SetPresetB(bool enable) {
  g_preset_b = enable;
}
bool preset_b() {
  return g_preset_b.load();
}
bool can_request_ui() {
  return g_installed.load() && g_uir_supported.load();
}
void SetHdrUiAlpha(bool enable) {
  g_hdr_ui_alpha = enable;
}
bool hdr_ui_alpha() {
  return g_hdr_ui_alpha.load();
}

std::string Status() {
  std::lock_guard lock(g_state_mutex);
  if (!g_installed) return g_hook_summary;
  std::string out = "sl.dlss_g " + g_ver_dlss_g.Text() + ", nvngx_dlssg " + g_ver_nvngx_dlssg.Text();
  if (g_seen_tag_mask != 0) {
    out += " | tags:";
    if (g_seen_tag_mask & (1u << 0)) out += " Depth";
    if (g_seen_tag_mask & (1u << 1)) out += " MV";
    if (g_seen_tag_mask & (1u << 2)) out += " HUDLess";
    if (g_seen_tag_mask & (1u << 3)) out += " UIColorAlpha";
    if (g_seen_tag_mask & (1u << 4)) out += " UIAlpha(8-bit)";
    if (g_seen_tag_mask & (1u << 5)) out += " Backbuffer";
  }
  if (!g_uir_supported.load()) {
    out += " | UI recomposition needs Streamline 2.11+ and nvngx_dlssg 310.5+";
  } else if (g_last_uir_rejected) {
    out += " | UI recomposition declined, retried game options";
  } else if (g_seen_options && g_last_mode == 0) {
    out += " | FG off";
  } else if (g_last_uir_sent) {
    out += " | UI recomposition request accepted";
    if (g_ui_alpha_injected) out += ", 8-bit HDR UIAlpha tagged";
  } else {
    out += g_preset_b.load() ? " | Waiting for FG options" : " | Game FG options";
  }
  return out;
}

}  // namespace npcmotion::dlss_fg
