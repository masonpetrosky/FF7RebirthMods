// SPDX-License-Identifier: MIT

#include "dlss_fg.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "common/links.hpp"
#include "fg_ui_alpha.hpp"
#include "library_version.hpp"

namespace npcmotion::dlss_fg {
namespace {

// Minimal ABI-exact Streamline 2.8–2.14+ definitions (from NVIDIA-RTX/Streamline include/sl_struct.h,
// sl_core_types.h, sl_consts.h, sl_dlss_g.h, sl_reflex.h). No Streamline SDK download needed.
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
enum class Result : uint32_t { eOk = 0, eWarnOutOfVRAM = 39 };  // Streamline 2.14.16 sl_result.h

using Feature = uint32_t;
constexpr Feature kFeatureDLSS_G = 1000;
constexpr Feature kFeatureReflex = 3;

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

struct DLSSGState : public BaseStructure {
  uint64_t estimatedVRAMUsageInBytes{};
  uint32_t status{}, minWidthOrHeight{}, numFramesActuallyPresented{}, numFramesToGenerateMax{};
  Boolean bReserved4{}, bIsVsyncSupportAvailable{};
  void* inputsProcessingCompletionFence{};
  uint64_t lastPresentInputsProcessingCompletionFenceValue{};
  Boolean bIsDynamicMFGSupported{};

  DLSSGState()
      : BaseStructure{
            nullptr, {0xcc8ac8e1, 0xa179, 0x44f5, {0x97, 0xfa, 0xe7, 0x41, 0x12, 0xf9, 0xbc, 0x61}}, kStructVersion4} {}
};

struct ReflexOptions : public BaseStructure {
  uint32_t mode{}, frameLimitUs{};
  bool useMarkersToOptimize{};
  uint16_t virtualKey{};
  uint32_t idThread{};
};
static_assert(sizeof(DLSSGState) == 88 && offsetof(DLSSGState, bIsVsyncSupportAvailable) == 57 &&
              offsetof(DLSSGState, bIsDynamicMFGSupported) == 80);
static_assert(sizeof(ReflexOptions) == 48 && offsetof(ReflexOptions, frameLimitUs) == 36);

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
using PFun_slDLSSGGetState = Result (*)(const ViewportHandle&, DLSSGState&, const DLSSGOptions*);
using PFun_slReflexSetOptions = Result (*)(const ReflexOptions&);
using PFun_slReflexSleep = Result (*)(const FrameToken&);

}  // namespace sl

LogFn g_logger = nullptr;
std::atomic<bool> g_preset_b{true};
std::atomic<bool> g_hdr_ui_alpha{true};
std::atomic<bool> g_log_tags{false};
std::atomic<bool> g_installed{false};
std::atomic<uint64_t> g_frame{0};

sl::PFun_slSetTag g_orig_set_tag = nullptr;
sl::PFun_slSetTagForFrame g_orig_set_tag_for_frame = nullptr;
sl::PFun_slGetFeatureFunction g_orig_get_feature_fn = nullptr;
sl::PFun_slDLSSGSetOptions g_orig_dlssg_set_options = nullptr;
std::atomic<sl::PFun_slReflexSetOptions> g_orig_reflex_set_options{};
std::atomic<sl::PFun_slReflexSleep> g_orig_reflex_sleep{};
std::atomic<bool> g_dynamic_runtime{}, g_vsync_supported{};
// A present may overlap a game options call. Publish the ceiling and ratio as one request.
struct FgRequest {
  int ceiling, multiplier;  // zero multiplier asks Streamline to choose
};
std::atomic<FgRequest> g_requested{};
std::atomic<int> g_dynamic{}, g_max_multiplier{}, g_applied{};
std::atomic<bool> g_reflex_ready{}, g_reflex_declined{};

// Loaded DLL versions (major, minor, build, rev).
uint64_t g_ver_interposer = 0, g_ver_dlss_g = 0, g_ver_nvngx_dlssg = 0;  // 0 = not loaded yet
// What UI recomposition (NVIDIA's preset B) needs: Streamline's option, and the runtime whose release notes
// bring it (DLSS 310.6).
constexpr uint64_t kStreamlineWithUi = PackVersion(2, 11, 0, 0), kRuntimeWithUi = PackVersion(310, 6, 0, 0);
std::string Loaded(uint64_t version) {
  return version == 0 ? "not loaded" : VersionText(version);
}
std::atomic<bool> g_uir_supported{false}, g_missing_versions{true};

// Observed runtime state (for status string and change-driven logging).
std::mutex g_state_mutex;
uint32_t g_seen_tag_mask = 0;
uint32_t g_last_mode = 0;
uint32_t g_last_num_gen = 0;
size_t g_last_opt_ver = 0;
std::atomic<bool> g_last_uir_sent{false};
bool g_last_uir_rejected = false;
bool g_accepted = false;
sl::DLSSGOptions g_accepted_options{};
uint32_t g_accepted_view{};
bool g_seen_options = false;
#ifdef FF7_MARKER_TRIAL
uint64_t g_trial_epoch = 0;
#endif
bool g_ui_alpha_injected = false;
uint64_t g_ui_alpha_dispatches = 0;
uint64_t g_tag_log_budget = 40;
uint64_t g_opt_log_budget = 20;
uint64_t g_sdr_log_budget = 30;
std::string g_hook_summary = "waiting for Streamline";

// Latest Slate UI SDR render target (CompositeSDRTexture: full-res B8G8R8A8_TYPELESS with 8-bit alpha)
// tracked per-frame from ClearRenderTargetView + Barrier callbacks.
std::atomic<void*> g_ui_sdr_res{nullptr};
std::mutex g_tag_mutex;
struct Sdr {
  ComPtr<ID3D12Resource> texture;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = {};
  D3D12_RESOURCE_STATES state = {};
  uint64_t frame = 0;
  uint64_t pending = 0;
  bool Available(uint64_t serial) const { return serial && (!pending || serial == pending); }
} g_sdr;
// Avoid taking the tag lock on unrelated command list callbacks.
std::atomic<uint64_t> g_pending_sdr{0};
std::atomic<uint32_t> g_output_width{0};
std::atomic<uint32_t> g_output_height{0};

UiAlphaPass g_ui_alpha_pass;

uint64_t (*g_serial)(void*) = nullptr;
struct SceneTag {
  UiAlphaSource source;
  ComPtr<ID3D12Resource> owner;
  void* cmd = nullptr;
  uint64_t serial = 0, frame = 0;
} g_scene;

void ClearTags() {
  std::lock_guard lock(g_tag_mutex);
  g_scene = {};
  g_sdr = {};
  g_pending_sdr = 0;
  g_ui_sdr_res = nullptr;
}

void Log(int level, const std::string& msg) {
  if (g_logger) g_logger(level, ("[DLSS-FG] " + msg).c_str());
}

// Streamline can load the DLSS-G libraries after the first Present. Avoid querying file
// metadata in the tag callbacks. Only retry while a version is still unknown.
void RefreshVersions() {
  uint64_t interposer, plugin, runtime;
  {
    std::lock_guard lock(g_state_mutex);
    interposer = g_ver_interposer;
    plugin = g_ver_dlss_g;
    runtime = g_ver_nvngx_dlssg;
  }
  if (interposer == 0) interposer = ModuleVersion(L"sl.interposer.dll");
  if (plugin == 0) plugin = ModuleVersion(L"sl.dlss_g.dll");
  if (runtime == 0) runtime = ModuleVersion(L"nvngx_dlssg.dll");
  std::lock_guard lock(g_state_mutex);
  g_ver_interposer = interposer;
  g_ver_dlss_g = plugin;
  g_ver_nvngx_dlssg = runtime;
  constexpr auto with_dynamic_sync = PackVersion(2, 14, 0, 0);
  g_dynamic_runtime = interposer >= with_dynamic_sync && plugin >= with_dynamic_sync;
  g_uir_supported = interposer >= kStreamlineWithUi && plugin >= kStreamlineWithUi && runtime >= kRuntimeWithUi;
  g_missing_versions = interposer == 0 || runtime == 0 || plugin == 0;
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

// A tag's texture if it is HDR10 of that size in a known state.
UiAlphaSource Hdr10Source(const sl::ResourceTag& tag, uint64_t width, uint32_t height) {
  if (!tag.resource || !tag.resource->native || tag.resource->type != sl::ResourceType::eTex2d ||
      tag.resource->state == ~0u)
    return {};
  auto* const texture = static_cast<ID3D12Resource*>(tag.resource->native);
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  if (desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM || (width != 0 && (desc.Width != width || desc.Height != height)))
    return {};
  return {texture, static_cast<D3D12_RESOURCE_STATES>(tag.resource->state)};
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
    ClearTags();
    ClearUIAlphaTagIfActive(vp, cmd_buf);
    return;
  }
  for (uint32_t i = 0; i < num_tags; ++i) {
    const sl::ResourceTag& t = tags[i];
    if (t.type == sl::kBufferTypeHUDLessColor) {
      auto source = Hdr10Source(t, 0, 0);
      const auto serial = g_serial ? g_serial(cmd_buf) : 0;
      std::lock_guard lock(g_tag_mutex);
      g_scene = {source, source.texture, cmd_buf, serial, g_frame.load()};
    }
    if (t.type != sl::kBufferTypeUIColorAndAlpha) continue;
    const auto serial = g_serial ? g_serial(cmd_buf) : 0;
    Sdr sdr;
    SceneTag tag;
    {
      std::lock_guard lock(g_tag_mutex);
      if (g_sdr.Available(serial)) sdr = g_sdr;
      if (serial && g_scene.cmd == cmd_buf && g_scene.serial == serial) {
        tag = std::move(g_scene);
        g_scene = {};
      }
    }
    const auto tagged_scene = tag.source;
    // If the game clears UIColorAndAlpha (menus, pause, loading), clear our UIAlpha tag too!
    if (!t.resource || !t.resource->native || t.resource->type != sl::ResourceType::eTex2d || !cmd_buf) {
      ClearTags();
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      continue;
    }
    auto* ui_tex = static_cast<ID3D12Resource*>(t.resource->native);
    const D3D12_RESOURCE_DESC ui_desc = ui_tex->GetDesc();
    if (ui_desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM) {
      ClearTags();
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      continue;
    }

    // Require CompositeSDRTexture seen lately with matching full-res dimensions: in this frame, whose recording up to
    // six presents may interrupt (as many as frame generation shows for a frame at the most).
    auto* ui_sdr = sdr.texture.Get();
    const auto sw = sdr.width, sh = sdr.height;
    const auto sdr_frame = sdr.frame;
    const uint64_t cur_frame = g_frame.load();
    if (!ui_sdr || sw != static_cast<uint32_t>(ui_desc.Width) || sh != ui_desc.Height || cur_frame > sdr_frame + 6) {
      ClearUIAlphaTagIfActive(vp, cmd_buf);
      continue;
    }

    // For DLSS-G's mix in HDR10 codes the pass needs both pictures; without the scene it is the game's plain opacity.
    UiAlphaSource scene;
    if (tagged_scene.texture) {
      const D3D12_RESOURCE_DESC desc = tagged_scene.texture->GetDesc();
      if (desc.Width == sw && desc.Height == sh) scene = tagged_scene;
    }
    const UiAlphaSource ui = scene.texture ? Hdr10Source(t, sw, sh) : UiAlphaSource{};
    ID3D12Resource* alpha_tex =
        g_ui_alpha_pass.Dispatch(cmd_buf, ui_sdr, sdr.format, sdr.state, sw, sh, 1, ui, scene, true);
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
               "state=0x%x invert=%u, %s)",
               sw, sh, static_cast<uint32_t>(sdr.format), static_cast<uint32_t>(sdr.state), 1u,
               ui.texture ? "for the mix in HDR10 codes" : "the game's own: no scene tag before it");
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

// The game sends Reflex options on mode changes, then calls Sleep once per simulation frame.
// Reapply only on that same thread. Never retain a caller-owned options chain.
thread_local sl::ReflexOptions t_reflex{};
thread_local int t_reflex_fps{};

sl::Result ReflexSetOptionsHook(const sl::ReflexOptions& in) {
  if (in.structVersion == sl::kStructVersion1 && !in.next) t_reflex = in;
  else {
    t_reflex = {};
    g_reflex_ready = false;
  }
  const auto set = g_orig_reflex_set_options.load();
  const int fps = g_dynamic.load();
  if (fps > 0 && t_reflex.structVersion && !g_reflex_declined) {
    auto opt = in;
    opt.frameLimitUs = std::max(in.frameLimitUs, (1000000u + fps - 1) / fps);
    if (set(opt) == sl::Result::eOk) {
      if (t_reflex_fps != fps) Log(0, "Dynamic FG Reflex interval " + std::to_string(opt.frameLimitUs) + " us");
      t_reflex_fps = fps;
      return sl::Result::eOk;
    }
    g_reflex_declined = true;
    Log(1, "Reflex declined the Dynamic FG cap. Restoring game options.");
  }
  t_reflex_fps = 0;
  return set(in);
}

sl::Result ReflexSleepHook(const sl::FrameToken& token) {
  if (t_reflex.structVersion) {
    if (!g_reflex_ready.load()) g_reflex_ready = true;
    if (std::max(0, g_dynamic.load()) != t_reflex_fps) ReflexSetOptionsHook(t_reflex);
  }
  return g_orig_reflex_sleep.load()(token);
}

// Ask only on the game's own options call. GetState consumes the presented-frame counter.
bool SupportsDynamic(const sl::ViewportHandle& vp) {
  void* fn = nullptr;
  if (g_orig_get_feature_fn(sl::kFeatureDLSS_G, "slDLSSGGetState", fn) != sl::Result::eOk || !fn) return false;
  sl::DLSSGState state;
  const auto result = reinterpret_cast<sl::PFun_slDLSSGGetState>(fn)(vp, state, nullptr);
  g_vsync_supported = result == sl::Result::eOk && state.bIsVsyncSupportAvailable == sl::eTrue;
  g_max_multiplier = result == sl::Result::eOk ? 1 + static_cast<int>(std::min(5u, state.numFramesToGenerateMax)) : 0;
  Log(0, "Dynamic FG capability " + std::to_string(state.bIsDynamicMFGSupported) + ", VSync " +
             std::to_string(state.bIsVsyncSupportAvailable) + ", max generated " +
             std::to_string(state.numFramesToGenerateMax) + ", result " +
             std::to_string(static_cast<unsigned>(result)));
  return result == sl::Result::eOk && state.bIsDynamicMFGSupported == sl::eTrue;
}

sl::Result DLSSGSetOptionsHook(const sl::ViewportHandle& vp, const sl::DLSSGOptions& in_opt) {
  const bool want_preset_b = g_preset_b.load();
  // Never truncate a future options structure or alter a version we cannot interpret.
  if (in_opt.structVersion < sl::kStructVersion1 || in_opt.structVersion > sl::kStructVersion5) {
    {
      std::lock_guard lock(g_state_mutex);
      g_accepted = false;
    }
    g_last_uir_sent = false;
    ClearTags();
    g_applied = 0;
    g_dynamic = ff7r::links::kFgUnavailable;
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
  const auto wanted = opt.mode == sl::DLSSGMode::eOn ? g_requested.load() : FgRequest{};
  const int ceiling = wanted.ceiling;
  const int previous = g_dynamic.load();
  int dynamic = 0, applied = 0;
  // Streamline can warn on every repeat while still generating frames. Resubmitting
  // the game's v3 options drops Preset B. Only retain a previously accepted mode,
  // never infer support for a new request from a warning.
  auto repeated = [&](sl::Result result, const sl::DLSSGOptions& request) {
    if (result != sl::Result::eWarnOutOfVRAM) return false;
    std::lock_guard lock(g_state_mutex);
    const auto& last = g_accepted_options;
    // An old acceptance cannot establish that the new viewport or new input formats work.
    // Compare fields, since caller-owned options can contain uninitialised padding.
    return g_accepted && g_accepted_view == vp.value && last.mode == request.mode && last.flags == request.flags &&
           last.structVersion == request.structVersion && last.numFramesToGenerate == request.numFramesToGenerate &&
           last.dynamicTargetFrameRate == request.dynamicTargetFrameRate &&
           last.enableUserInterfaceRecomposition == request.enableUserInterfaceRecomposition &&
           last.dynamicResWidth == request.dynamicResWidth && last.dynamicResHeight == request.dynamicResHeight &&
           last.numBackBuffers == request.numBackBuffers && last.mvecDepthWidth == request.mvecDepthWidth &&
           last.mvecDepthHeight == request.mvecDepthHeight && last.colorWidth == request.colorWidth &&
           last.colorHeight == request.colorHeight && last.colorBufferFormat == request.colorBufferFormat &&
           last.mvecBufferFormat == request.mvecBufferFormat && last.depthBufferFormat == request.depthBufferFormat &&
           last.hudLessBufferFormat == request.hudLessBufferFormat && last.uiBufferFormat == request.uiBufferFormat &&
           last.queueParallelismMode == request.queueParallelismMode;
  };
  sl::Result dynamic_result = sl::Result::eOk;
  // The game repeats its FG options each frame while enabled. Probe once on entry and
  // latch failures until the player switches FG or the dynamic request off.
  if (!ceiling) {
    g_reflex_declined = false;
  } else if (!g_dynamic_runtime || !g_reflex_ready) {
    dynamic = ff7r::links::kFgWaiting;
  } else if (g_reflex_declined || previous == ff7r::links::kFgDeclined) {
    dynamic = ff7r::links::kFgDeclined;
  } else if (previous == ff7r::links::kFgUnavailable || (previous <= 0 && !SupportsDynamic(vp)) ||
             (wanted.multiplier && g_max_multiplier < 2)) {
    dynamic = ff7r::links::kFgUnavailable;
  } else {
    auto request = opt;
    request.structVersion = sl::kStructVersion5;
    const int multiplier = std::min(wanted.multiplier, g_max_multiplier.load());
    if (multiplier == 0) {
      request.mode = sl::DLSSGMode::eDynamic;
      request.dynamicTargetFrameRate = static_cast<float>(ff7r::links::GenerationTarget(ceiling));
    } else if (multiplier == 1) {
      // Temporary 1x while the game still wants FG. A real game-off call keeps the game's own flags.
      request.mode = sl::DLSSGMode::eOff;
      request.flags |= 1u << 3;  // sl::DLSSGFlags::eRetainResourcesWhenOff
    } else {
      request.mode = sl::DLSSGMode::eOn;
      request.numFramesToGenerate = static_cast<uint32_t>(multiplier - 1);
    }
    dynamic_result = g_orig_dlssg_set_options(vp, request);
    if (dynamic_result == sl::Result::eOk ||
        (previous == ceiling && g_applied == multiplier && repeated(dynamic_result, request))) {
      dynamic = ceiling;
      applied = multiplier;
      opt = request;
    } else {
      dynamic = ff7r::links::kFgDeclined;
    }
  }
  if (previous != dynamic || g_applied != applied) {
    g_applied = applied;
    g_dynamic = dynamic;
    if (applied > 0)
      Log(0, "Adaptive FG " + std::to_string(applied) + "x, Reflex limit " + std::to_string(dynamic) + " fps");
    else if (dynamic > 0)
      Log(0, "Dynamic FG target " + std::to_string(ff7r::links::GenerationTarget(dynamic)) + " fps, Reflex limit " +
                 std::to_string(dynamic) + " fps");
    else if (dynamic < 0) Log(1, "Dynamic FG unavailable, retaining game FG options.");
  }
  sl::Result result = dynamic > 0 ? dynamic_result : g_orig_dlssg_set_options(vp, modify ? opt : in_opt);
  const bool retained = dynamic > 0 ? result == sl::Result::eWarnOutOfVRAM : previous <= 0 && repeated(result, opt);
  const bool rejected = modify && result != sl::Result::eOk && !retained;
  if (rejected) {
    // Preserve the game's FG mode if this driver declines the extra options.
    result = g_orig_dlssg_set_options(vp, in_opt);
  }
  const bool uir_enabled = (result == sl::Result::eOk || retained) && !rejected && opt.mode != sl::DLSSGMode::eOff &&
                           opt.structVersion >= sl::kStructVersion4 &&
                           opt.enableUserInterfaceRecomposition == sl::Boolean::eTrue;

  if (retained) {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) Log(1, "Streamline warned of low VRAM while repeating accepted FG options.");
  }
  bool should_log = false;
  {
    std::lock_guard lock(g_state_mutex);
    const bool changed = !g_seen_options || g_last_mode != static_cast<uint32_t>(opt.mode) ||
                         g_last_num_gen != opt.numFramesToGenerate || g_last_opt_ver != in_opt.structVersion ||
                         g_last_uir_sent != uir_enabled || g_last_uir_rejected != rejected;
#ifdef FF7_MARKER_TRIAL
    if (changed) ++g_trial_epoch;
#endif
    g_seen_options = true;
    g_accepted = !rejected && (retained || result == sl::Result::eOk);
    if (g_accepted) {
      g_accepted_view = vp.value;
      g_accepted_options = opt;
    }
    g_last_mode = static_cast<uint32_t>(opt.mode);
    g_last_num_gen = opt.numFramesToGenerate;
    g_last_opt_ver = in_opt.structVersion;
    g_last_uir_sent = uir_enabled;
    if (!uir_enabled) ClearTags();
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
  if (r == sl::Result::eOk && feature == sl::kFeatureReflex && name && std::strcmp(name, "slReflexSleep") == 0 && fn) {
    g_orig_reflex_sleep = reinterpret_cast<sl::PFun_slReflexSleep>(fn);
    fn = reinterpret_cast<void*>(&ReflexSleepHook);
  }
  if (r == sl::Result::eOk && feature == sl::kFeatureReflex && name && std::strcmp(name, "slReflexSetOptions") == 0 &&
      fn) {
    g_orig_reflex_set_options = reinterpret_cast<sl::PFun_slReflexSetOptions>(fn);
    fn = reinterpret_cast<void*>(&ReflexSetOptionsHook);
  }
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
void SetDispatchHooks(BeginDispatchFn begin_fn, EndDispatchFn end_fn, uint64_t (*serial)(void*)) {
  g_serial = serial;
  g_ui_alpha_pass.begin_dispatch = begin_fn;
  g_ui_alpha_pass.end_dispatch = end_fn;
}

void Initialize(bool enable_preset_b, bool enable_hdr_ui_alpha, bool log_tags) {
  g_preset_b = enable_preset_b;
  g_hdr_ui_alpha = enable_hdr_ui_alpha;
  g_log_tags = log_tags;
}

int DynamicFg(int target, bool* vsync) {
  int maximum, applied;
  return AdaptiveFg(target, 0, &maximum, &applied, vsync);
}

int AdaptiveFg(int ceiling, int multiplier, int* maximum, int* applied, bool* vsync) {
  g_requested.store({ceiling, std::clamp(multiplier, 0, 6)});
  const int active = g_dynamic.load();
  *maximum = active > 0 ? g_max_multiplier.load() : 0;
  *applied = active > 0 ? g_applied.load() : 0;
  *vsync = active > 0 && g_vsync_supported.load();
  return active;
}

void Shutdown() {
  if (auto original = g_orig_reflex_sleep.load())
    SwapPointers(reinterpret_cast<void*>(&ReflexSleepHook), reinterpret_cast<void*>(original));
  if (auto original = g_orig_reflex_set_options.load())
    SwapPointers(reinterpret_cast<void*>(&ReflexSetOptionsHook), reinterpret_cast<void*>(original));
  if (g_orig_set_tag) SwapPointers(reinterpret_cast<void*>(&SetTagHook), reinterpret_cast<void*>(g_orig_set_tag));
  if (g_orig_set_tag_for_frame)
    SwapPointers(reinterpret_cast<void*>(&SetTagForFrameHook), reinterpret_cast<void*>(g_orig_set_tag_for_frame));
  if (g_orig_get_feature_fn)
    SwapPointers(reinterpret_cast<void*>(&GetFeatureFunctionHook), reinterpret_cast<void*>(g_orig_get_feature_fn));
  if (g_orig_dlssg_set_options)
    SwapPointers(reinterpret_cast<void*>(&DLSSGSetOptionsHook), reinterpret_cast<void*>(g_orig_dlssg_set_options));
  {
    std::lock_guard lock(g_ui_alpha_pass.mutex);
    g_ui_alpha_pass.Shutdown();
  }
  ClearTags();
  g_installed = false;
}

#ifdef FF7_MARKER_TRIAL
bool TrialSlate(const void* res, uint64_t& epoch, uint32_t& rate) {
  if (!res || res != g_ui_sdr_res.load() || !g_last_uir_sent || !g_preset_b || !g_hdr_ui_alpha) return false;
  std::lock_guard lock(g_state_mutex);
  epoch = g_trial_epoch;
  rate = 1 + g_last_num_gen;
  return g_last_mode == 1 && g_last_num_gen >= 1 && g_last_num_gen <= 5 && g_ui_alpha_injected;
}
#endif
void EndRecording(uint64_t serial, bool submitted) {
  if (!serial || g_pending_sdr.load() != serial) return;
  std::lock_guard lock(g_tag_mutex);
  if (g_sdr.pending != serial) return;
  if (submitted) g_sdr.pending = 0;
  else {
    g_sdr = {};
    g_ui_sdr_res = nullptr;
  }
  g_pending_sdr = 0;
}

void OnClearRtv(uint64_t serial, void* d3d12_resource, const float color[4]) {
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
  if (color[3] < 0.99f || !g_preset_b || !g_hdr_ui_alpha || !g_last_uir_sent) return;

  std::lock_guard lock(g_tag_mutex);
  if (!serial || !g_preset_b || !g_hdr_ui_alpha || !g_last_uir_sent) return;
  g_sdr = {res,         static_cast<uint32_t>(desc.Width),  desc.Height,
           desc.Format, D3D12_RESOURCE_STATE_RENDER_TARGET, g_frame.load(),
           serial};
  g_pending_sdr = serial;
  g_ui_sdr_res = d3d12_resource;
}

void OnBarrier(void* commands, const void* d3d12_resource, uint32_t old_d3d12_state, uint32_t new_d3d12_state) {
  if (d3d12_resource && d3d12_resource == g_ui_sdr_res.load()) {
    const auto serial = g_serial ? g_serial(commands) : 0;
    {
      std::lock_guard lock(g_tag_mutex);
      if (g_sdr.texture.Get() != d3d12_resource) return;
      if (!g_sdr.Available(serial)) {
        g_sdr = {};
        g_ui_sdr_res = nullptr;
        g_pending_sdr = 0;
        return;
      }
      g_pending_sdr = g_sdr.pending = serial;
      g_sdr.state = static_cast<D3D12_RESOURCE_STATES>(new_d3d12_state);
    }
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
  g_ui_alpha_pass.Presented();
  {
    std::lock_guard lock(g_tag_mutex);
    if (frame - g_scene.frame > 6) g_scene = {};
    if (frame - g_sdr.frame > 6) {
      g_pending_sdr = 0;
      g_sdr = {};
      g_ui_sdr_res = nullptr;
    }
  }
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
    void* reflex = nullptr;
    if (g_orig_get_feature_fn(sl::kFeatureReflex, "slReflexSetOptions", reflex) == sl::Result::eOk && reflex) {
      g_orig_reflex_set_options = reinterpret_cast<sl::PFun_slReflexSetOptions>(reflex);
      SwapPointers(reflex, reinterpret_cast<void*>(&ReflexSetOptionsHook));
    }
    void* sleep = nullptr;
    if (g_orig_get_feature_fn(sl::kFeatureReflex, "slReflexSleep", sleep) == sl::Result::eOk && sleep) {
      g_orig_reflex_sleep = reinterpret_cast<sl::PFun_slReflexSleep>(sleep);
      SwapPointers(sleep, reinterpret_cast<void*>(&ReflexSleepHook));
    }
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
           static_cast<unsigned long long>(frame), n_tag, n_tag_f, n_feat, n_opt, Loaded(g_ver_interposer).c_str(),
           Loaded(g_ver_dlss_g).c_str(), Loaded(g_ver_nvngx_dlssg).c_str());
  Log(0, msg);
  {
    std::lock_guard lock(g_state_mutex);
    g_hook_summary = msg;
  }
  g_installed = true;
}

void SetPresetB(bool enable) {
  g_preset_b = enable;
  if (!enable) ClearTags();
}
bool preset_b() {
  return g_preset_b.load();
}
bool can_request_ui() {
  return g_installed.load() && g_uir_supported.load();
}
void SetHdrUiAlpha(bool enable) {
  g_hdr_ui_alpha = enable;
  if (!enable) ClearTags();
}
bool hdr_ui_alpha() {
  return g_hdr_ui_alpha.load();
}

std::string Status() {
  std::lock_guard lock(g_state_mutex);
  if (!g_installed) return g_hook_summary;
  std::string out = "Streamline " + Loaded(g_ver_interposer) + ", sl.dlss_g " + Loaded(g_ver_dlss_g) +
                    ", nvngx_dlssg " + Loaded(g_ver_nvngx_dlssg);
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
    out += " | Preset B (separate HUD) needs Streamline 2.11+ and nvngx_dlssg 310.6+. Normal FG can still work.";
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
