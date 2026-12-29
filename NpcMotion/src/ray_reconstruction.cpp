// SPDX-License-Identifier: MIT

#include "ray_reconstruction.hpp"

#include <windows.h>
#include <d3d12.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers_dlssd_d3d.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

#include "common/adapter.hpp"
#include "common/links.hpp"
#include "kRrGuides.h"
#include "kRrShowGuide.h"
#include "library_version.hpp"
#include "rr_preset.hpp"

namespace npcmotion::rr {
namespace {

using Microsoft::WRL::ComPtr;

// --- The driver's NGX exports ----------------------------------------------------------------------------------------
// The game's NGX static library calls these through pointers it resolved from _nvngx.dll (the DLSS hooks swap two of
// them); calling the exports directly works in the game's NGX context, so no second NVSDK_NGX_D3D12_Init is needed.
using CreateFn = NVSDK_NGX_Result(NVSDK_CONV*)(ID3D12GraphicsCommandList*, NVSDK_NGX_Feature,
                                               const NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
using EvaluateFn = NVSDK_NGX_Result(NVSDK_CONV*)(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*,
                                                 const NVSDK_NGX_Parameter*, PFN_NVSDK_NGX_ProgressCallback);
using ParametersFn = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Parameter**);
using DestroyFn = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Parameter*);
using ReleaseFn = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Handle*);
struct Exports {
  CreateFn create = nullptr;
  EvaluateFn evaluate = nullptr;
  ParametersFn allocate = nullptr;
  ParametersFn capabilities = nullptr;
  DestroyFn destroy = nullptr;
  ReleaseFn release = nullptr;
};
Exports g_ngx;

}  // namespace
}  // namespace npcmotion::rr

// The SDK's functions that its helpers (nvsdk_ngx_helpers_dlssd_d3d.h) call. NVIDIA implements them in its static
// library, which keeps its own NGX state and would need its own NVSDK_NGX_D3D12_Init: here the parameter functions
// call the parameter block's own methods (as NVIDIA's do) and the feature functions go to the driver's exports.
// The offline test (tests/rr_test.cpp) links NVIDIA's static library instead, the way the game does.
#if !defined(NPCMOTION_RR_WITH_NGX_LIBRARY)
extern "C" {
void NVSDK_CONV NVSDK_NGX_Parameter_SetF(NVSDK_NGX_Parameter* p, const char* name, float value) {
  p->Set(name, value);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetUI(NVSDK_NGX_Parameter* p, const char* name, unsigned int value) {
  p->Set(name, value);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetI(NVSDK_NGX_Parameter* p, const char* name, int value) {
  p->Set(name, value);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetD3d12Resource(NVSDK_NGX_Parameter* p, const char* name, ID3D12Resource* value) {
  p->Set(name, value);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetVoidPointer(NVSDK_NGX_Parameter* p, const char* name, void* value) {
  p->Set(name, value);
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetF(NVSDK_NGX_Parameter* p, const char* name, float* value) {
  return p->Get(name, value);
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetUI(NVSDK_NGX_Parameter* p, const char* name, unsigned int* value) {
  return p->Get(name, value);
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetVoidPointer(NVSDK_NGX_Parameter* p, const char* name, void** value) {
  return p->Get(name, value);
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetI(NVSDK_NGX_Parameter* p, const char* name, int* value) {
  return p->Get(name, value);
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D12_CreateFeature(ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature,
                                                          NVSDK_NGX_Parameter* params, NVSDK_NGX_Handle** handle) {
  const auto create = npcmotion::rr::g_ngx.create;
  return create != nullptr ? create(list, feature, params, handle) : NVSDK_NGX_Result_Fail;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D12_EvaluateFeature(ID3D12GraphicsCommandList* list,
                                                            const NVSDK_NGX_Handle* handle,
                                                            const NVSDK_NGX_Parameter* params,
                                                            PFN_NVSDK_NGX_ProgressCallback callback) {
  const auto evaluate = npcmotion::rr::g_ngx.evaluate;
  return evaluate != nullptr ? evaluate(list, handle, params, callback) : NVSDK_NGX_Result_Fail;
}
// The helpers' C variant (they pass no progress callback); the driver exports only the one above.
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D12_EvaluateFeature_C(ID3D12GraphicsCommandList* list,
                                                              const NVSDK_NGX_Handle* handle,
                                                              const NVSDK_NGX_Parameter* params,
                                                              PFN_NVSDK_NGX_ProgressCallback_C) {
  const auto evaluate = npcmotion::rr::g_ngx.evaluate;
  return evaluate != nullptr ? evaluate(list, handle, params, nullptr) : NVSDK_NGX_Result_Fail;
}
}
#endif

namespace npcmotion::rr {
namespace {

void (*g_log)(int level, const char* text) = nullptr;

// A texture our ray tracing writes for an evaluation, with the count of its writes (common/links.hpp): given while
// that count moves on; after `stale` evaluations in a row with no new write it is not given.
struct WrittenTexture {
  unsigned long long last = 0;
  int unchanged = 0;

  template <typename Link>
  ID3D12Resource* Take(Link& link, int stale) {
    if (link.Find() != ff7r::links::Found::kYes) return nullptr;
    void* texture = nullptr;
    unsigned long long stamp = 0;
    if (link.fn(&texture, &stamp) == 0 || texture == nullptr) return nullptr;
    if (stamp == last) {
      if (++unchanged > stale) return nullptr;
    } else {
      last = stamp;
      unchanged = 0;
    }
    return static_cast<ID3D12Resource*>(texture);
  }
};

// Our ray tracing's specular hit distance (FF7RebirthRayTracing's export FF7RT_SpecularHitDistance; its docs/plan.md,
// stage 6, "Every effect as NVIDIA intends"): the guide reflections need (NVIDIA's DLSS-RR Integration Guide, 3.4.9),
// an R32_FLOAT texture of world cm from the primary surface to the reflection's first hit, 65504 at the sky, in
// NON_PIXEL_SHADER_RESOURCE as DLSS reads its inputs. Given while that add-on's RR form of its reflections runs and its
// count of writes moves on (a stale texture, after two evaluations with no new write, is not given).
ID3D12Resource* RayTracingHitDistance() {
  static WrittenTexture written;
  return written.Take(ff7r::links::SpecularHitDistance(), 2);
}

// The screen-space subsurface scattering guide (FF7RebirthRayTracing's export FF7RT_SubsurfaceGuide, its
// src/sss_guide.hpp; NVIDIA's guide, 3.4.12): an R16_FLOAT texture of luminance(colour after the game's subsurface pass
// - colour before it), 0 off subsurface materials, written at that pass's last draw. Only this frame's is given: a
// frame with no subsurface pixel on screen has no such pass, and the last frame's guide would be of another picture.
ID3D12Resource* RayTracingSubsurfaceGuide() {
  static WrittenTexture written;
  return written.Take(ff7r::links::SubsurfaceGuide(), 0);
}

// SetTestHitDistance's texture, while it is used.
std::atomic<bool> g_test_hit_distance_used{false};
std::atomic<ID3D12Resource*> g_test_hit_distance{nullptr};

void Log(int level, const std::string& text) {
  if (g_log != nullptr) g_log(level, text.c_str());
}

std::string Hex(unsigned value) {
  char text[16];
  snprintf(text, sizeof(text), "0x%08X", value);
  return text;
}

// The Vegetation and Hair Fix's copy of the scene colour as it was before this frame's soft edges
// (FF7VH_ColorBeforeSoftEdges, asked for in `color`'s format), or null with the reason in `why`: none taken this frame,
// or not of the format and size of Ray Reconstruction's colour (NVIDIA's DLSS-RR guide, 3.4.11: the noisy colour before
// any transparencies, in the colour's format). `color` is the game's upscaler input, another texture than the RGBA16F
// scene colour the copy is of. It switches between R11G11B10_FLOAT and RGBA16F. Guide view 5 shows the two alike but
// under the soft edges, the game's glows and characters as they move (docs/ray-reconstruction.md).
ID3D12Resource* ColorBeforeSoftEdges(ID3D12Resource* color, const char** why) {
  auto& link = ff7r::links::ColorBeforeSoftEdges();
  switch (link.Find()) {
    case ff7r::links::Found::kNotLoaded:
      *why = "no Vegetation and Hair Fix";
      return nullptr;
    case ff7r::links::Found::kNoExport:
      *why = "the Vegetation and Hair Fix has no FF7VH_ColorBeforeSoftEdges";
      return nullptr;
    case ff7r::links::Found::kYes:
      break;
  }
  void* texture = nullptr;
  void* scene = nullptr;
  if (link.fn(static_cast<int>(color->GetDesc().Format), &texture, &scene) == 0 || texture == nullptr) {
    *why = "no current soft-edge copy for this format";
    return nullptr;
  }
  auto* const copy = static_cast<ID3D12Resource*>(texture);
  const D3D12_RESOURCE_DESC a = copy->GetDesc(), b = color->GetDesc();
  if (a.Format != b.Format || a.Width != b.Width || a.Height != b.Height) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      Log(1, "Ray Reconstruction: the soft edges' copy is " + std::to_string(a.Width) + "x" + std::to_string(a.Height) +
                 " in DXGI format " + std::to_string(a.Format) + ", the colour " + std::to_string(b.Width) + "x" +
                 std::to_string(b.Height) + " in " + std::to_string(b.Format) +
                 (scene == color ? " (the same texture)" : "") + ".");
    }
    *why = "the soft edges' copy is not of the colour's format and size";
    return nullptr;
  }
  return copy;
}

// Logged at the feature's creation so a session shows which one runs; its version decides the models it is asked
// for (rr_preset.hpp, PresetForLibrary).
LoadedLibrary LoadedRayReconstruction() {
  return FindLoadedLibrary(kRayReconstructionFiles);
}

// Both views must keep the same model, even if the overlay selection changes between creations.
std::atomic<uint32_t> g_preset_setting{kPresetAuto};
uint32_t g_view_setting = kPresetAuto;
uint32_t g_preset = 0;

// The development trace (SetTrace): lines left, and the time it was armed.
std::atomic<bool> g_trace{false};
std::atomic<int> g_trace_lines{0};
std::atomic<int64_t> g_trace_start{0};

void TraceLine(const std::string& what) {
  if (g_trace_lines.fetch_sub(1) <= 0) return;
  LARGE_INTEGER now, frequency;
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&frequency);
  char line[320];
  snprintf(line, sizeof(line), "Ray Reconstruction trace +%.3f ms [thread %lu] %s",
           double(now.QuadPart - g_trace_start.load()) * 1000.0 / double(frequency.QuadPart), GetCurrentThreadId(),
           what.c_str());
  if (g_log != nullptr) g_log(0, line);
}

constexpr D3D12_RESOURCE_STATES kReadable =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

std::atomic<bool> g_wanted{false};
std::atomic<int> g_guide_view{0};
std::atomic<bool> g_game_recreated{false};

// The base pass's G-buffer targets A, B and C, held (AddRef) so a pointer never outlives its texture; `g_generation`
// counts the base passes seen, so an evaluation only uses a G-buffer bound since the previous one.
std::mutex g_gbuffer_mutex;
ID3D12Resource* g_gbuffer[3] = {};
DXGI_FORMAT g_gbuffer_format[3] = {};
std::atomic<ID3D12Resource*> g_tracked[3] = {};  // the same pointers, for OnBarrier without the lock
std::atomic<uint32_t> g_state[3] = {};           // their latest states in recording order (for the trace only)
std::atomic<uint64_t> g_generation{0};

// Everything below is touched under g_mutex: the game evaluates DLSS from one thread, the overlay reads the status.
std::mutex g_mutex;
bool g_initialized = false;
bool g_unavailable = false;
NVSDK_NGX_Parameter* g_params = nullptr;
// The features (both of the game's creation values, g_key): the one in use, and from the first camera cut a second
// (RayReconstructionKeepView; RayTracing/docs/plan.md, "The world's light kept through the menu"). At a cut
// (a run of the game's history resets: the pause menu's opening is one, its close another) the view with the longer
// history is kept, with its last frame's camera (the world's before the menu; at the menu's close the world's again,
// not the menu's), and the run's frames go to the other feature, reset as the game asks. The first frame after the run
// decides, as its camera is the new view's (the run's first frame can still have the camera before the cut: session
// 97), or the first after it with a camera read that frame, within kPendingFrames (session 98: after the menu's close
// the screen is black for a few frames, no character drawn, and the camera read stays the menu stage's; those frames
// go on in the run's feature): where the cut began in another view (the menu), a view kept at an earlier cut with that
// camera resumes its history there (the world after the menu as it was before it), provided the world stood still
// (StoodStill); else the new view goes on from the run's frames. A cut that ends where it began (the game's reset with
// the camera unmoved) starts that view anew as the game asks, and a history kept of it is dropped.
// (Until 2026-12-24 a view resumed without the last two conditions. A scene that cuts from one speaker to the other and
// back to the same camera got a face of seconds ago under the one there now. And after a load, whose pictures have no
// character to read a camera from, the camera read last was compared with itself: the title's 3,080 frames of history
// came back for the new scene's first picture.)
struct View {
  NVSDK_NGX_Handle* feature = nullptr;
  std::string request;   // what this view asked for, even if the overlay has since changed
  bool reset = true;     // its next evaluation starts its history anew (made, or last another view's)
  bool kept = false;     // its history was kept at a cut, for a cut back to `camera`
  Matrices camera{};     // the camera of its last frame
  uint64_t frames = 0;   // evaluations since its history started
  uint64_t kept_at = 0;  // g_evaluations when kept
};
View g_views[2];
int g_view = 0;                                // the one in use
bool g_keep_view = true;                       // the ini's RayReconstructionKeepView
bool g_one_view = false;                       // no second feature for the game's present values (StayWithOne)
uint64_t g_card_mb = 0;                        // the card's own video memory (0 not asked yet)
std::atomic<bool> g_transparency_guide{true};  // the ini's RayReconstructionTransparencyGuide
std::atomic<bool> g_subsurface_guide{true};    // the ini's RayReconstructionSubsurfaceGuide
std::atomic<bool> g_blur_guide{true};          // the ini's RayReconstructionBlurGuide
std::atomic<bool> g_motion_blur_after{true};   // the ini's RayReconstructionMotionBlurAfter
bool g_in_cut = false;                         // the last evaluation was in a run of the game's resets
bool g_cut_away = false;  // that run began in another view than the one kept (a view kept at an earlier cut)
bool g_pending = false;   // that run is over, its decision waiting for a camera read that frame
uint32_t g_pending_frames = 0;
constexpr uint32_t kPendingFrames = 90;  // about 1.5 s: then it is a new view
struct FeatureKey {
  unsigned width = 0, height = 0, out_width = 0, out_height = 0;
  int quality = -1, flags = 0, output_subrects = 0;
  bool operator==(const FeatureKey&) const = default;
};
FeatureKey g_key;
FeatureKey g_failed_key;  // a creation that failed: not tried again until the game creates its DLSS anew
bool g_failed = false;
uint64_t g_failed_at = 0;                 // g_evaluations then
std::atomic<bool> g_does_not_run{false};  // not available, or its creation failed (OneSize)
// The size of the frames, where it is not the feature's, and how many had it in a row (SizeStays).
unsigned g_new_width = 0, g_new_height = 0;
uint32_t g_new_frames = 0;
bool g_reset_next = true;
uint64_t g_evaluations = 0;  // calls handed here
uint64_t g_timed = 0;        // evaluations given the measured frame time
uint64_t g_own_camera = 0;   // and their own frame's camera
uint64_t g_before_packed = 0, g_before_wide = 0;
uint64_t g_ran = 0;  // Ray Reconstruction evaluations
uint64_t g_fallbacks = 0;
uint64_t g_used_generation = 0;
std::string g_status = "off";
std::string g_last_fallback;

// Released a few evaluations later, when the GPU is done with the frames that used them.
constexpr uint64_t kReleaseDelay = 8;
constexpr uint64_t kFailedWait = 3600;  // from a creation that failed to the next try, at another size
struct RetiredResource {
  ComPtr<ID3D12Resource> resource;
  uint64_t at;
};
struct RetiredFeature {
  NVSDK_NGX_Handle* handle;
  uint64_t at;
};
std::vector<RetiredResource> g_retired_resources;
std::vector<RetiredFeature> g_retired_features;

// The guides pass: plain D3D12 objects, made on the game's device.
struct GuideConstants {
  float world_to_view[3][4];  // TranslatedWorldToView's rows
  float projection_scale[2];  // ViewToClip[0][0], [1][1]
  uint32_t size[2];           // the render size
  uint32_t output_size[2];    // ShowGuide: the output size
  uint32_t guide;             // ShowGuide: which guide
  uint32_t given;             // ShowGuide 6 and 8: a guide is given
};
static_assert(sizeof(GuideConstants) == 20 * 4);
constexpr uint32_t kSetSize = 12;  // t0-t5, u0-u3, t6-t7 (rr_guides.hlsl)
constexpr uint32_t kSets = 8;      // a ring, so a set is not rewritten while the GPU may still read it
struct Pass {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> guides, show;
  ComPtr<ID3D12DescriptorHeap> heap;
  UINT increment = 0;
  uint32_t next_set = 0;
  ComPtr<ID3D12Resource> textures[3];  // diffuse albedo, specular albedo, normals and roughness
  uint32_t width = 0, height = 0;
  bool failed = false;
};
Pass g_pass;

// A frame left to the game's DLSS. Logged when the reason changes, the first 10 times (the overlay keeps the count and
// the last reason), so reasons that alternate cannot flood the log.
bool Fallback(const std::string& why) {
  static int logged = 0;
  ++g_fallbacks;
  g_reset_next = true;
  if (why != g_last_fallback) {
    g_last_fallback = why;
    if (logged++ < 10)
      Log(1, "Ray Reconstruction: " + why + "; this frame uses the game's DLSS (fallback " +
                 std::to_string(g_fallbacks) + ")");
  }
  return false;
}

void ReleaseRetired(bool all) {
  for (size_t i = 0; i < g_retired_resources.size();)
    if (all || g_retired_resources[i].at <= g_evaluations)
      g_retired_resources.erase(g_retired_resources.begin() + static_cast<ptrdiff_t>(i));
    else ++i;
  for (size_t i = 0; i < g_retired_features.size();)
    if (all || g_retired_features[i].at <= g_evaluations) {
      if (g_ngx.release != nullptr) g_ngx.release(g_retired_features[i].handle);
      g_retired_features.erase(g_retired_features.begin() + static_cast<ptrdiff_t>(i));
    } else {
      ++i;
    }
}

bool InitializeNgx() {
  g_initialized = true;
  HMODULE ngx = GetModuleHandleW(L"_nvngx.dll");
  if (ngx == nullptr) {
    g_status = "not available: NGX is not loaded";
    return false;
  }
  g_ngx.create = reinterpret_cast<CreateFn>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_CreateFeature"));
  g_ngx.evaluate = reinterpret_cast<EvaluateFn>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_EvaluateFeature"));
  g_ngx.allocate = reinterpret_cast<ParametersFn>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_AllocateParameters"));
  g_ngx.capabilities = reinterpret_cast<ParametersFn>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_GetCapabilityParameters"));
  g_ngx.destroy = reinterpret_cast<DestroyFn>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_DestroyParameters"));
  g_ngx.release = reinterpret_cast<ReleaseFn>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_ReleaseFeature"));
  if (g_ngx.create == nullptr || g_ngx.evaluate == nullptr || g_ngx.allocate == nullptr ||
      g_ngx.capabilities == nullptr || g_ngx.destroy == nullptr || g_ngx.release == nullptr) {
    g_status = "not available: NGX exports missing";
    return false;
  }
  NVSDK_NGX_Parameter* caps = nullptr;
  NVSDK_NGX_Result result = g_ngx.capabilities(&caps);
  if (NVSDK_NGX_FAILED(result) || caps == nullptr) {
    g_status = "not available: NGX capability query failed " + Hex(result);
    return false;
  }
  int available = 0, needs_driver = 0, init_result = 0;
  NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available);
  NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needs_driver);
  NVSDK_NGX_Parameter_GetI(caps, NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &init_result);
  g_ngx.destroy(caps);
  Log(0, "Ray Reconstruction: NGX reports available=" + std::to_string(available) + ", needs a newer driver=" +
             std::to_string(needs_driver) + ", feature init result " + Hex(static_cast<unsigned>(init_result)));
  if (needs_driver != 0) {
    g_status = "not available: needs a newer NVIDIA driver";
    return false;
  }
  if (available == 0) {
    g_status = "not available: the game's NGX does not offer it (nvngx_dlssd.dll not found on its search path?)";
    return false;
  }
  result = g_ngx.allocate(&g_params);
  if (NVSDK_NGX_FAILED(result) || g_params == nullptr) {
    g_params = nullptr;
    g_status = "not available: NGX parameter allocation failed " + Hex(result);
    return false;
  }
  return true;
}

// The game's values in its parameter block (the creation's sizes and flags stay in it next to each evaluation's).
unsigned GetU(const NVSDK_NGX_Parameter* p, const char* name, unsigned fallback = 0) {
  unsigned v = 0;
  return NVSDK_NGX_SUCCEED(p->Get(name, &v)) ? v : fallback;
}
int GetI(const NVSDK_NGX_Parameter* p, const char* name, int fallback = 0) {
  int v = 0;
  return NVSDK_NGX_SUCCEED(p->Get(name, &v)) ? v : fallback;
}
float GetF(const NVSDK_NGX_Parameter* p, const char* name, float fallback) {
  float v = 0;
  return NVSDK_NGX_SUCCEED(p->Get(name, &v)) ? v : fallback;
}
ID3D12Resource* GetR(const NVSDK_NGX_Parameter* p, const char* name) {
  ID3D12Resource* r = nullptr;
  return NVSDK_NGX_SUCCEED(p->Get(name, &r)) ? r : nullptr;
}

// Every view's feature retired and its history forgotten (the game's DLSS made anew, other sizes, Ray Reconstruction
// switched off).
void DropViews() {
  for (View& v : g_views) {
    if (v.feature != nullptr) g_retired_features.push_back({v.feature, g_evaluations + kReleaseDelay});
    v = View();
  }
  g_view = 0;
  g_one_view = false;
}

// The same camera, to what a history can resume at: the matrices' entries within 1e-4 (0.006 degrees), the
// translation within 1 mm. Out, the most either differs by.
bool SameCamera(const Matrices& a, const Matrices& b, float* entries, float* translation) {
  *entries = *translation = 0;
  for (int i = 0; i < 16; ++i) {
    if (!std::isfinite(a.world_to_view[i]) || !std::isfinite(b.world_to_view[i]) || !std::isfinite(a.view_to_clip[i]) ||
        !std::isfinite(b.view_to_clip[i]))
      return false;
    const float d = std::fabs(a.world_to_view[i] - b.world_to_view[i]);
    if (i >= 12 && i < 15) *translation = std::max(*translation, d);
    else *entries = std::max(*entries, d);
    *entries = std::max(*entries, std::fabs(a.view_to_clip[i] - b.view_to_clip[i]));
  }
  return *entries <= 1e-4f && *translation <= 0.1f;  // NaN fails
}

// Whether the world's clock stood between two frames, as the pause menu has it: only then is a view as it was left.
// Without a clock it is taken to have stood.
bool StoodStill(const Matrices& a, const Matrices& b) {
  return !(a.world_time >= 0) || !(b.world_time >= 0) || std::fabs(b.world_time - a.world_time) <= 0.25f;
}

// The preset hint for every quality mode.
void SetPresetHints(uint32_t preset) {
  for (const char* hint : {NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance,
                           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality})
    NVSDK_NGX_Parameter_SetUI(g_params, hint, preset);
}

// The guide shader divides by the two projection scales and transforms world
// normals with the view basis. Reject a zeroed or unrelated constant buffer even
// when every number is finite. Allow off-centre perspective and reverse-Z far planes.
bool ValidView(const Matrices& m) {
  const float* v = m.world_to_view;
  const float* p = m.view_to_clip;
  if (p[0] <= 0.0f || p[5] <= 0.0f || p[14] <= 0.0f || std::fabs(p[11] - 1.0f) > 1e-3f || std::fabs(p[15]) > 1e-3f ||
      std::fabs(v[15] - 1.0f) > 1e-3f)
    return false;
  for (int r = 0; r < 3; ++r) {
    if (std::fabs(v[r * 4 + 3]) > 1e-3f) return false;
    for (int c = r; c < 3; ++c) {
      float dot = 0.0f;
      for (int k = 0; k < 3; ++k) dot += v[r * 4 + k] * v[c * 4 + k];
      if (!(std::fabs(dot - (r == c ? 1.0f : 0.0f)) <= 0.005f)) return false;
    }
  }
  return true;
}

// NVIDIA's RR guide sections 3.2 and 5.5. Query the denoiser's own callback on
// a fresh capability block. It writes its parameters, so never use the game's block
// or our evaluation block. Unreal owns the active view and may round its dimensions.
void CheckOptimalSize(const FeatureKey& key) {
  NVSDK_NGX_Parameter* caps = nullptr;
  NVSDK_NGX_Result result = g_ngx.capabilities(&caps);
  unsigned w = 0, h = 0, max_w = 0, max_h = 0, min_w = 0, min_h = 0;
  float sharpness = 0.0f;
  if (NVSDK_NGX_SUCCEED(result) && caps) {
    result = NGX_DLSSD_GET_OPTIMAL_SETTINGS(caps, key.out_width, key.out_height,
                                            static_cast<NVSDK_NGX_PerfQuality_Value>(key.quality), &w, &h, &max_w,
                                            &max_h, &min_w, &min_h, &sharpness);
    g_ngx.destroy(caps);
  }
  if (NVSDK_NGX_FAILED(result) || w == 0 || h == 0) {
    Log(1, "Ray Reconstruction: no recommended render size from NGX (" + Hex(result) +
               "). Using the game's validated fixed view.");
    return;
  }
  // (The game rounds up: 2259x1271 at 58%, where NVIDIA's Balanced is 2227x1253.)
  const bool matches = std::abs(static_cast<int>(w) - static_cast<int>(key.width)) * 50 <= static_cast<int>(w) &&
                       std::abs(static_cast<int>(h) - static_cast<int>(key.height)) * 50 <= static_cast<int>(h);
  char line[192];
  snprintf(line, sizeof(line),
           "Ray Reconstruction: NGX recommends %ux%u for mode %d at %ux%u. The fixed view is %ux%u.", w, h, key.quality,
           key.out_width, key.out_height, key.width, key.height);
  Log(matches ? 0 : 1, line);
}

// What a feature takes of video memory, by its output: 470 MB at 3840x2160 in the game (preset F, 1080p inside).
constexpr uint64_t FeatureMb(uint64_t width, uint64_t height) {
  return width * height * 60 >> 20;
}
// The second one is for the pause menu's close alone: no more than a sixteenth of what the card has beyond 8 GB, about
// what the game with our lighting takes at 1440p.
constexpr bool FitsSecond(uint64_t card_mb, uint64_t width, uint64_t height) {
  return card_mb == 0 || card_mb >= 8192 + 16 * FeatureMb(width, height);
}
static_assert(FitsSecond(15922, 3840, 2160) && !FitsSecond(11994, 3840, 2160) && FitsSecond(11994, 2560, 1440) &&
              !FitsSecond(8188, 1920, 1080));  // cards of 16, 12 and 8 GB as DXGI names them

bool RoomForSecond(ID3D12GraphicsCommandList* list, const FeatureKey& key) {
  if (g_card_mb == 0) {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&device))))
      g_card_mb = ff7r::CardMemoryMb(ff7r::AdapterOf(device.Get()).Get());
  }
  return FitsSecond(g_card_mb, key.out_width, key.out_height);
}

// A camera cut asked for the second feature and there will be none: the first goes on, its history started anew here
// and at every cut.
bool StayWithOne(const std::string& why) {
  g_one_view = true;
  g_pending = g_cut_away = false;
  g_view = 1 - g_view;
  View& view = g_views[g_view];
  view.reset = true;
  view.kept = false;
  view.frames = 0;
  Log(0, "Ray Reconstruction: no second feature (" + why + "): each camera cut starts the one's history anew.");
  return true;
}

// Whether to have the feature for this size of frames. Each size takes one of its own, made in tens of ms, 470 MB at
// 4K, with no history yet: one is made for a size that stays. The game's dynamic resolution, which moves the size as
// the load changes, is held while this is on (addon.cpp, HoldRenderSize), so what comes here is a change of the
// graphics options, or the frames before the hold takes. They are left to the game's DLSS meanwhile, fewer than Ray
// Tracing's lighting waits for before it goes off (its kOffAfter, 30).
bool SizeStays(const FeatureKey& key) {
  constexpr uint32_t kSettleFrames = 20;
  if (g_views[g_view].feature == nullptr || (key.width == g_key.width && key.height == g_key.height)) {
    g_new_frames = 0;
    return true;
  }
  if (key.width != g_new_width || key.height != g_new_height) g_new_frames = 0;
  g_new_width = key.width;
  g_new_height = key.height;
  return ++g_new_frames >= kSettleFrames;
}

bool EnsureFeature(ID3D12GraphicsCommandList* list, const FeatureKey& key) {
  const bool recreated = g_game_recreated.exchange(false);
  View& view = g_views[g_view];
  if (view.feature != nullptr && key == g_key && !recreated) return true;
  // What failed fails again with the same values. At another size it may not, but for want of memory it likely does,
  // and with the game's dynamic resolution free again sizes come by the second: one of them is tried now and then.
  if (g_failed && !recreated && (key == g_failed_key || g_evaluations - g_failed_at < kFailedWait)) return false;
  if (recreated || !(key == g_key)) DropViews();  // both made for the old values
  NVSDK_NGX_Handle*& feature = g_views[g_view].feature;
  const bool second = g_views[1 - g_view].feature != nullptr;
  if (second && !RoomForSecond(list, key))
    return StayWithOne("about " + std::to_string(FeatureMb(key.out_width, key.out_height)) +
                       " MB, too much for a card of " + std::to_string(g_card_mb) + " MB");
  if (!second) CheckOptimalSize(key);
  // The game's original 310.3 runtime misinterprets F. Check before and after lazy loading.
  if (!second) g_view_setting = g_preset_setting.load();
  const uint32_t chosen = RequestedPreset(g_view_setting);
  const char* const why = g_view_setting == kPresetAuto ? "Auto, SDK 310.9.16 default" : "RayReconstructionPreset";
  std::string lacks;
  LoadedLibrary library = LoadedRayReconstruction();
  g_preset = PresetForLibrary(chosen, library.version, &lacks);
  SetPresetHints(g_preset);
  NVSDK_NGX_DLSSD_Create_Params create = {};
  create.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
  create.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;  // the roughness in the normals' .w
  create.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_HW;
  create.InWidth = key.width;
  create.InHeight = key.height;
  create.InTargetWidth = key.out_width;
  create.InTargetHeight = key.out_height;
  create.InPerfQualityValue = static_cast<NVSDK_NGX_PerfQuality_Value>(key.quality);
  create.InFeatureCreateFlags = key.flags;
  create.InEnableOutputSubrects = key.output_subrects != 0;
  NVSDK_NGX_Result result = NGX_D3D12_CREATE_DLSSD_EXT(list, 1, 1, &feature, g_params, &create);
  bool made = NVSDK_NGX_SUCCEED(result) && feature != nullptr;
  if (made && library.version == 0) {
    library = LoadedRayReconstruction();
    const uint32_t fits = PresetForLibrary(g_preset, library.version, &lacks);
    if (fits != g_preset) {  // loaded at this creation, without the model asked for: made again with one it has
      g_retired_features.push_back({feature, g_evaluations + kReleaseDelay});
      feature = nullptr;
      g_preset = fits;
      SetPresetHints(g_preset);
      result = NGX_D3D12_CREATE_DLSSD_EXT(list, 1, 1, &feature, g_params, &create);
      made = NVSDK_NGX_SUCCEED(result) && feature != nullptr;
    }
  }
  const std::string outcome = made ? "created" : "creation failed " + Hex(result);
  const std::string instead =
      g_preset == chosen ? "" : std::string(", in the place of ") + PresetLetter(chosen) + ": " + lacks;
  char line[640];
  snprintf(
      line, sizeof(line),
      "Ray Reconstruction: %sfeature for %ux%u -> %ux%u, quality mode %d, flags 0x%X, preset %c asked (%s%s)%s: %s",
      second ? "a second " : "", key.width, key.height, key.out_width, key.out_height, key.quality,
      create.InFeatureCreateFlags, PresetLetter(g_preset), why, instead.c_str(),
      second      ? ", for the views a camera cut keeps"
      : recreated ? " (the game recreated its DLSS)"
                  : "",
      outcome.c_str());
  Log(made ? 0 : (second ? 1 : 2), line);
  if (made && !second) Log(0, "Ray Reconstruction: running from " + library.text);
  if (!made) {
    feature = nullptr;
    if (second) return StayWithOne("its creation failed");
    g_key = {};
    g_failed = true;
    g_failed_key = key;
    g_failed_at = g_evaluations;
    g_does_not_run = true;
    return false;
  }
  g_failed = false;
  g_does_not_run = false;
  g_key = key;
  View& made_view = g_views[g_view];
  made_view.request = FeatureRequest(library.version, g_preset);
  made_view.reset = true;
  made_view.kept = false;
  made_view.frames = 0;
  return true;
}

bool CreatePass(ID3D12Device* device, std::string* why) {
  g_pass.device = device;
  D3D12_DESCRIPTOR_RANGE ranges[3] = {};
  ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  ranges[0].NumDescriptors = 6;
  ranges[0].OffsetInDescriptorsFromTableStart = 0;
  ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  ranges[1].NumDescriptors = 4;
  ranges[1].OffsetInDescriptorsFromTableStart = 6;
  ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;  // the guide view's colour and colour before transparency
  ranges[2].NumDescriptors = 2;
  ranges[2].BaseShaderRegister = 6;
  ranges[2].OffsetInDescriptorsFromTableStart = 10;
  D3D12_ROOT_PARAMETER params[2] = {};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[0].Constants.Num32BitValues = sizeof(GuideConstants) / 4;
  params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable.NumDescriptorRanges = 3;
  params[1].DescriptorTable.pDescriptorRanges = ranges;
  params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  D3D12_ROOT_SIGNATURE_DESC root = {2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
  ComPtr<ID3DBlob> blob, error;
  if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
      FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                         IID_PPV_ARGS(&g_pass.root)))) {
    *why = "the guides pass's root signature could not be made";
    return false;
  }
  D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = g_pass.root.Get();
  pso.CS = {kRrGuides, sizeof(kRrGuides)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_pass.guides)))) {
    *why = "the guides pass's pipeline could not be made";
    return false;
  }
  pso.CS = {kRrShowGuide, sizeof(kRrShowGuide)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_pass.show)))) {
    *why = "the guide view's pipeline could not be made";
    return false;
  }
  const D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSetSize * kSets,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_pass.heap)))) {
    *why = "the guides pass's descriptor heap could not be made";
    return false;
  }
  g_pass.increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  return true;
}

bool EnsureTextures(uint32_t width, uint32_t height, std::string* why) {
  if (g_pass.textures[0] != nullptr && g_pass.width == width && g_pass.height == height) return true;
  for (ComPtr<ID3D12Resource>& texture : g_pass.textures)
    if (texture != nullptr) g_retired_resources.push_back({std::move(texture), g_evaluations + kReleaseDelay});
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  static const wchar_t* const kNames[3] = {L"NpcMotion RR diffuse albedo", L"NpcMotion RR specular albedo",
                                           L"NpcMotion RR normals and roughness"};
  for (int i = 0; i < 3; ++i) {
    if (FAILED(g_pass.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, kReadable, nullptr,
                                                      IID_PPV_ARGS(&g_pass.textures[i])))) {
      for (ComPtr<ID3D12Resource>& texture : g_pass.textures) texture.Reset();
      *why = "the guide textures could not be made";
      return false;
    }
    g_pass.textures[i]->SetName(kNames[i]);
  }
  g_pass.width = width;
  g_pass.height = height;
  return true;
}

DXGI_FORMAT TypedFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
      return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
      return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
      return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
      return format;
  }
}

// Writes this evaluation's descriptor set and records the guides pass; `set` is kept for the guide view.
bool RunGuides(ID3D12GraphicsCommandList* list, ID3D12Resource* output, uint32_t color_width, uint32_t color_height,
               uint32_t width, uint32_t height, const Matrices& m, uint32_t* set, std::string* why) {
  if (g_pass.failed) {
    *why = "the guides pass could not be made";
    return false;
  }
  if (g_pass.device == nullptr) {
    ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || !CreatePass(device.Get(), why)) {
      g_pass.failed = true;
      Log(2, "Ray Reconstruction: " + *why);
      return false;
    }
  }
  // Held while this pass records (OnGBuffer may swap the targets from another thread); the game keeps its own
  // references for the GPU's use.
  ComPtr<ID3D12Resource> gbuffer[3];
  DXGI_FORMAT formats[3];
  uint64_t generation;
  {
    std::lock_guard lock(g_gbuffer_mutex);
    for (int i = 0; i < 3; ++i) {
      gbuffer[i] = g_gbuffer[i];
      formats[i] = g_gbuffer_format[i];
    }
    generation = g_generation.load();
  }
  if (gbuffer[0] == nullptr || gbuffer[1] == nullptr || gbuffer[2] == nullptr) {
    *why = "no G-buffer seen";
    return false;
  }
  if (generation == g_used_generation) {
    *why = "no base pass since the last evaluation";
    return false;
  }
  for (const ComPtr<ID3D12Resource>& g : gbuffer) {
    const D3D12_RESOURCE_DESC d = g->GetDesc();
    if (d.Width < width || d.Height < height) {
      *why = "the G-buffer is smaller than the render size";
      return false;
    }
  }
  if (!EnsureTextures(color_width, color_height, why)) return false;
  g_used_generation = generation;

  *set = g_pass.next_set++ % kSets;
  const D3D12_CPU_DESCRIPTOR_HANDLE cpu_base = {g_pass.heap->GetCPUDescriptorHandleForHeapStart().ptr +
                                                SIZE_T(*set) * kSetSize * g_pass.increment};
  auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_base.ptr + SIZE_T(i) * g_pass.increment}; };
  auto srv = [&](ID3D12Resource* r, DXGI_FORMAT format, uint32_t i) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d = {};
    d.Format = format;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1;
    g_pass.device->CreateShaderResourceView(r, &d, at(i));
  };
  auto uav = [&](ID3D12Resource* r, DXGI_FORMAT format, uint32_t i) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d = {};
    d.Format = format;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g_pass.device->CreateUnorderedAccessView(r, nullptr, &d, at(i));
  };
  for (int i = 0; i < 3; ++i) srv(gbuffer[i].Get(), TypedFormat(formats[i]), i);
  for (int i = 0; i < 3; ++i) srv(g_pass.textures[i].Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 3 + i);
  for (int i = 0; i < 3; ++i) uav(g_pass.textures[i].Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 6 + i);
  const DXGI_FORMAT output_format = output != nullptr ? TypedFormat(output->GetDesc().Format) : DXGI_FORMAT_UNKNOWN;
  if (output != nullptr && output_format != DXGI_FORMAT_UNKNOWN) uav(output, output_format, 9);
  else uav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 9);  // a null view: only the guide view writes it
  for (uint32_t i = 10; i < kSetSize; ++i) srv(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, i);  // ShowGuide's, 5 and 6

  GuideConstants c = {};
  for (int r = 0; r < 3; ++r)
    for (int k = 0; k < 4; ++k) c.world_to_view[r][k] = m.world_to_view[r * 4 + k];
  c.projection_scale[0] = m.view_to_clip[0];
  c.projection_scale[1] = m.view_to_clip[5];
  c.size[0] = width;
  c.size[1] = height;

  // No barriers on the G-buffer: when the GPU reaches the game's DLSS call the targets are shader resources (0xC0),
  // as the game only ever switches them between that and render target (0x4), and its lighting reads them before
  // DLSS. The states the barrier events report cannot tell that: the game records the base pass on worker threads and
  // resolves some transitions when it submits, so in recording order its 0x4 -> 0xC0 sometimes comes after the DLSS
  // call (docs/ray-reconstruction.md, the barrier trace).
  if (g_ran == 0) {
    char line[160];
    snprintf(line, sizeof(line), "Ray Reconstruction: G-buffer formats %d/%d/%d", formats[0], formats[1], formats[2]);
    Log(0, line);
  }
  D3D12_RESOURCE_BARRIER to_uav[3] = {}, to_read[3] = {};
  for (int i = 0; i < 3; ++i) {
    to_uav[i].Type = to_read[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_uav[i].Transition.pResource = to_read[i].Transition.pResource = g_pass.textures[i].Get();
    to_uav[i].Transition.Subresource = to_read[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    to_uav[i].Transition.StateBefore = to_read[i].Transition.StateAfter = kReadable;
    to_uav[i].Transition.StateAfter = to_read[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  }
  list->ResourceBarrier(3, to_uav);
  ID3D12DescriptorHeap* heaps[] = {g_pass.heap.Get()};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(g_pass.root.Get());
  list->SetPipelineState(g_pass.guides.Get());
  list->SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
  list->SetComputeRootDescriptorTable(
      1, {g_pass.heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(*set) * kSetSize * g_pass.increment});
  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  list->ResourceBarrier(3, to_read);
  return true;
}

// Development: one guide over DLSS's output (after Ray Reconstruction wrote it). 5 to 8 read `color`, 5 also `before`
// (the colour before transparency; null: none given), 6 and 8 `change` (the subsurface and the blur guide), in
// NON_PIXEL_SHADER_RESOURCE as DLSS reads them.
void ShowGuide(ID3D12GraphicsCommandList* list, ID3D12Resource* output, uint32_t set, uint32_t width, uint32_t height,
               int guide, ID3D12Resource* color, ID3D12Resource* before, ID3D12Resource* change) {
  if (output == nullptr || TypedFormat(output->GetDesc().Format) == DXGI_FORMAT_UNKNOWN) return;
  if (guide >= 5) {
    const SIZE_T base =
        g_pass.heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(set) * kSetSize * g_pass.increment;
    D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
    v.Format = TypedFormat(color->GetDesc().Format);
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    g_pass.device->CreateShaderResourceView(color, &v, {base + 10 * SIZE_T(g_pass.increment)});
    const bool changes = guide == 6 || guide == 8;
    if (changes) v.Format = DXGI_FORMAT_R16_FLOAT;
    g_pass.device->CreateShaderResourceView(changes ? change : before, &v, {base + 11 * SIZE_T(g_pass.increment)});
  }
  const D3D12_RESOURCE_DESC d = output->GetDesc();
  GuideConstants c = {};
  c.size[0] = width;
  c.size[1] = height;
  c.output_size[0] = static_cast<uint32_t>(d.Width);
  c.output_size[1] = d.Height;
  c.guide = static_cast<uint32_t>(guide);
  c.given = (guide == 6 || guide == 8) && change != nullptr ? 1 : 0;
  D3D12_RESOURCE_BARRIER uav = {};
  uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  uav.UAV.pResource = output;
  list->ResourceBarrier(1, &uav);
  ID3D12DescriptorHeap* heaps[] = {g_pass.heap.Get()};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(g_pass.root.Get());
  list->SetPipelineState(g_pass.show.Get());
  list->SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
  list->SetComputeRootDescriptorTable(
      1, {g_pass.heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(set) * kSetSize * g_pass.increment});
  list->Dispatch((c.output_size[0] + 7) / 8, (c.output_size[1] + 7) / 8, 1);
  list->ResourceBarrier(1, &uav);
}

}  // namespace

void SetLogger(void (*log)(int level, const char* text)) {
  g_log = log;
}

void SetPreset(uint32_t preset) {
  g_preset_setting = preset >= kPresetD && preset <= kPresetF ? preset : kPresetAuto;
}

uint32_t PresetSetting() {
  return g_preset_setting.load();
}

void SetTransparencyGuide(bool on) {
  g_transparency_guide = on;
}
bool transparency_guide() {
  return g_transparency_guide.load();
}

void SetSubsurfaceGuide(bool on) {
  g_subsurface_guide = on;
}

void SetMotionBlurAfter(bool on) {
  g_motion_blur_after = on;
}

void SetBlurGuide(bool on) {
  g_blur_guide = on;
}

void SetKeepView(bool on) {
  std::lock_guard lock(g_mutex);
  g_keep_view = on;
  g_one_view = false;
  for (View& v : g_views) v.kept = false;
}

void SetCardMemory(uint64_t mb) {
  std::lock_guard lock(g_mutex);
  g_card_mb = mb;
  g_one_view = false;
}

void ResetHistory() {
  std::lock_guard lock(g_mutex);
  g_reset_next = true;
}

void SetWanted(bool on) {
  const bool was = g_wanted.exchange(on);
  if (was == on) return;
  std::lock_guard lock(g_mutex);
  g_reset_next = true;
  for (View& v : g_views) v.kept = false;  // the world went on without them
  if (!g_unavailable) g_status = on ? "waiting for the game's DLSS" : "off";
  Log(0, on ? "Ray Reconstruction on." : "Ray Reconstruction off: the game's DLSS super resolution.");
  if (on && g_trace) {
    LARGE_INTEGER armed;
    QueryPerformanceCounter(&armed);
    g_trace_start = armed.QuadPart;
    g_trace_lines = 120;
  }
}

void SetTrace(bool on) {
  g_trace = on;
}

void TraceMarker(const char* what) {
  if (g_trace_lines.load(std::memory_order_relaxed) > 0) TraceLine(what);
}

bool wanted() {
  return g_wanted;
}

bool OneSize() {
  return g_wanted && !g_does_not_run.load(std::memory_order_relaxed);
}

void SetGuideView(int guide) {
  g_guide_view = guide < 0 || guide > 8 ? 0 : guide;
}

int guide_view() {
  return g_guide_view;
}

void OnGBuffer(ID3D12Resource* a, ID3D12Resource* b, ID3D12Resource* c, uint32_t format_a, uint32_t format_b,
               uint32_t format_c) {
  ID3D12Resource* const targets[3] = {a, b, c};
  const uint32_t formats[3] = {format_a, format_b, format_c};
  std::lock_guard lock(g_gbuffer_mutex);
  for (int i = 0; i < 3; ++i) {
    if (g_gbuffer[i] != targets[i]) {
      if (targets[i] != nullptr) targets[i]->AddRef();
      if (g_gbuffer[i] != nullptr) g_gbuffer[i]->Release();
      g_gbuffer[i] = targets[i];
      g_tracked[i] = targets[i];
    }
    g_gbuffer_format[i] = static_cast<DXGI_FORMAT>(formats[i]);
    g_state[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }
  ++g_generation;
  if (g_trace_lines.load(std::memory_order_relaxed) > 0) {
    char what[96];
    snprintf(what, sizeof(what), "the base pass binds the G-buffer (A %p)", static_cast<void*>(a));
    TraceLine(what);
  }
}

void OnBarrier(const void* resource, uint32_t old_state, uint32_t new_state) {
  if (resource == nullptr) return;
  for (int i = 0; i < 3; ++i) {
    if (g_tracked[i].load(std::memory_order_relaxed) != resource) continue;
    if (old_state != new_state) g_state[i] = new_state;
    if (g_trace_lines.load(std::memory_order_relaxed) > 0) {
      char what[96];
      snprintf(what, sizeof(what), "barrier on GBuffer%c: 0x%X -> 0x%X", "ABC"[i], old_state, new_state);
      TraceLine(what);
    }
  }
}

bool Evaluate(ID3D12GraphicsCommandList* list, NVSDK_NGX_Parameter* game, float pre_exposure, const Matrices* matrices,
              bool camera_now, float measured_frame_ms) {
  if (!g_wanted) return false;
  std::lock_guard lock(g_mutex);
  ++g_evaluations;
  if (g_trace_lines.load(std::memory_order_relaxed) > 0) {
    char what[96];
    snprintf(what, sizeof(what), "DLSS evaluation; tracked states 0x%X/0x%X/0x%X", g_state[0].load(), g_state[1].load(),
             g_state[2].load());
    TraceLine(what);
  }
  ReleaseRetired(false);
  if (g_unavailable) return false;
  if (!g_initialized && !InitializeNgx()) {
    g_unavailable = true;
    g_does_not_run = true;
    Log(2, "Ray Reconstruction " + g_status + "; the game's DLSS keeps running.");
    return false;
  }
  if (list == nullptr || game == nullptr) return Fallback("no command list or NGX parameters");
  if (matrices != nullptr) {
    for (int i = 0; i < 16; ++i)
      if (!std::isfinite(matrices->world_to_view[i]) || !std::isfinite(matrices->view_to_clip[i]))
        return Fallback("non-finite View matrices");
    if (!ValidView(*matrices)) return Fallback("invalid View basis or projection");
  }
  const bool game_reset = GetI(game, NVSDK_NGX_Parameter_Reset) != 0;
  // A camera cut, a run of the game's resets (g_views): as it starts, the view with the longer history kept and the
  // run's frames on the other feature; at the first frame after it, a kept view with its camera resumes.
  const bool cut = game_reset && !g_in_cut, run_over = !game_reset && g_in_cut;
  g_in_cut = game_reset;
  static int cut_lines = 0;  // at most 80 a session: four a pause menu
  const bool keep_view = g_keep_view && !g_one_view;
  if (keep_view && cut) {
    View& now = g_views[g_view];
    View& other = g_views[1 - g_view];
    // The menu's close: the world's kept. (A view the world has moved on from has nothing to come back for.)
    const bool keep_other = other.kept && other.frames > now.frames && StoodStill(other.camera, now.camera);
    View& kept = keep_other ? other : now;
    View& run = keep_other ? now : other;
    if (!keep_other) {
      now.kept = now.frames > 0;
      now.kept_at = g_evaluations;
      g_view = 1 - g_view;
    }
    const uint64_t dropped = run.frames;
    run.kept = false;
    run.reset = true;
    g_cut_away = keep_other;
    g_pending = false;
    g_pending_frames = 0;
    char line[320];
    float entries = 0, translation = 0;
    if (kept.kept && matrices != nullptr) SameCamera(kept.camera, *matrices, &entries, &translation);
    snprintf(line, sizeof(line),
             "Ray Reconstruction: a camera cut; %s of %llu frames kept (the cut's first frame's camera %.2g, %.2g cm "
             "from its), the cut's frames on the other feature (%llu frames of history dropped).",
             keep_other ? "the view kept at an earlier cut" : "the view before it",
             static_cast<unsigned long long>(kept.kept ? kept.frames : 0), entries, translation,
             static_cast<unsigned long long>(dropped));
    if (cut_lines++ < 80) Log(0, line);
  } else if (keep_view && (run_over || g_pending) && !camera_now && g_pending_frames < kPendingFrames) {
    g_pending = true;  // the camera is an earlier frame's: the decision waits, these frames on the run's feature
    ++g_pending_frames;
  } else if (keep_view && (run_over || g_pending)) {
    g_pending = false;
    View& now = g_views[g_view];  // the run's
    View& other = g_views[1 - g_view];
    float entries = 0, translation = 0;
    const bool compared = other.kept && matrices != nullptr && camera_now;
    const bool same = compared && SameCamera(other.camera, *matrices, &entries, &translation);
    const bool still = compared && StoodStill(other.camera, *matrices);
    const bool back = same && still && g_cut_away;
    char line[320];
    if (same && !still) {
      other.kept = false;
      snprintf(line, sizeof(line),
               "Ray Reconstruction: the cut is back to a camera of %llu evaluations before, but the world's clock ran "
               "%.2f s: a new view, its history from the cut's frames.",
               static_cast<unsigned long long>(g_evaluations - other.kept_at),
               matrices->world_time - other.camera.world_time);
    } else if (same && !back) {
      other.kept = false;  // the game reset this very view: its history is not to come back
      snprintf(line, sizeof(line),
               "Ray Reconstruction: the cut is to the same view (its camera within %.2g, %.2g cm): its history "
               "started anew as the game asks, the one kept of it dropped.",
               entries, translation);
    } else if (back) {
      now.kept = false;  // only the run's frames
      other.kept = false;
      g_view = 1 - g_view;
      snprintf(line, sizeof(line),
               "Ray Reconstruction: the cut is back to the view kept %llu evaluations before (its camera within %.2g, "
               "%.2g cm, the world's clock %.2f s on, %u frames after the cut's with no camera read): its history of "
               "%llu frames resumes.",
               static_cast<unsigned long long>(g_evaluations - other.kept_at), entries, translation,
               matrices->world_time - other.camera.world_time, g_pending_frames,
               static_cast<unsigned long long>(other.frames));
    } else if (compared) {
      snprintf(line, sizeof(line),
               "Ray Reconstruction: the cut is to a new view, its history from the cut's frames (the view kept is "
               "%.2g, %.2g cm from it; %u frames after the cut's with no camera read).",
               entries, translation, g_pending_frames);
    } else {
      other.kept = other.kept && camera_now;
      snprintf(line, sizeof(line),
               "Ray Reconstruction: the cut is to a new view, its history from the cut's frames (%s).",
               camera_now ? "no view kept" : "no camera read since the cut");
    }
    if (cut_lines++ < 80) Log(0, line);
    g_pending_frames = 0;
  }
  if (matrices == nullptr) return Fallback("no View matrices read yet");

  ID3D12Resource* color = GetR(game, NVSDK_NGX_Parameter_Color);
  ID3D12Resource* const output = GetR(game, NVSDK_NGX_Parameter_Output);
  ID3D12Resource* const depth = GetR(game, NVSDK_NGX_Parameter_Depth);
  ID3D12Resource* const motion = GetR(game, NVSDK_NGX_Parameter_MotionVectors);
  if (color == nullptr || output == nullptr || depth == nullptr || motion == nullptr)
    return Fallback("the game's evaluation lacks an input");
  const unsigned width = GetU(game, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width);
  const unsigned height = GetU(game, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height);
  if (width == 0 || height == 0) return Fallback("no render size in the game's evaluation");
  // The guides are written from the top-left corner; a view elsewhere in the textures would need offsets.
  if (GetU(game, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X) != 0 ||
      GetU(game, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y) != 0)
    return Fallback("the game's colour is not at the textures' top-left corner");

  FeatureKey key;
  key.width = GetU(game, NVSDK_NGX_Parameter_Width);
  key.height = GetU(game, NVSDK_NGX_Parameter_Height);
  key.out_width = GetU(game, NVSDK_NGX_Parameter_OutWidth);
  key.out_height = GetU(game, NVSDK_NGX_Parameter_OutHeight);
  key.quality = GetI(game, NVSDK_NGX_Parameter_PerfQualityValue, -1);
  key.flags = GetI(game, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags);
  key.output_subrects = GetI(game, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects);
  if (key.width == 0 || key.height == 0 || key.out_width == 0 || key.out_height == 0 || key.quality < 0)
    return Fallback("the game's creation values are not readable");
  if (key.quality == NVSDK_NGX_PerfQuality_Value_UltraQuality || key.quality > NVSDK_NGX_PerfQuality_Value_DLAA)
    return Fallback("unsupported Ray Reconstruction quality mode");
  constexpr int expected = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                           NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
  if ((key.flags & expected) != expected || (key.flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0)
    return Fallback("expected HDR, unjittered render-size motion vectors and reverse Z");
  // Keep only options understood by RR. Auto-exposure and sharpening belong to SR.
  key.flags &= expected | NVSDK_NGX_DLSS_Feature_Flags_AlphaUpscaling;
  // The game makes its super resolution for its mode's best size, not for its frames': those are a little larger at
  // 58%, and larger by half at 100%, where it takes Quality's (docs/recon.md, "Dynamic resolution limits"). Ray
  // Reconstruction takes frames of one size, so its feature is made for theirs, in the mode NVIDIA has for frames of
  // the output's own size where they are of that.
  if (width > key.out_width || height > key.out_height) return Fallback("render extent exceeds the output");
  key.width = width;
  key.height = height;
  if (width == key.out_width && height == key.out_height) key.quality = NVSDK_NGX_PerfQuality_Value_DLAA;
  const D3D12_RESOURCE_DESC color_desc = color->GetDesc();
  NVSDK_NGX_D3D12_DLSSD_Eval_Params eval = {};
  eval.InDepthSubrectBase = {GetU(game, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X),
                             GetU(game, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y)};
  eval.InMVSubrectBase = {GetU(game, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X),
                          GetU(game, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y)};
  eval.InOutputSubrectBase = {GetU(game, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X),
                              GetU(game, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y)};
  const auto fits = [](const D3D12_RESOURCE_DESC& desc, uint32_t w, uint32_t h, uint32_t x, uint32_t y) {
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1 && w <= desc.Width &&
           h <= desc.Height && x <= desc.Width - w && y <= desc.Height - h;
  };
  if (!fits(color_desc, width, height, 0, 0) ||
      !fits(depth->GetDesc(), width, height, eval.InDepthSubrectBase.X, eval.InDepthSubrectBase.Y) ||
      !fits(motion->GetDesc(), width, height, eval.InMVSubrectBase.X, eval.InMVSubrectBase.Y) ||
      !fits(output->GetDesc(), key.out_width, key.out_height, eval.InOutputSubrectBase.X, eval.InOutputSubrectBase.Y))
    return Fallback("the game's DLSS subrect is outside a texture");
  eval.InJitterOffsetX = GetF(game, NVSDK_NGX_Parameter_Jitter_Offset_X, 0.0f);
  eval.InJitterOffsetY = GetF(game, NVSDK_NGX_Parameter_Jitter_Offset_Y, 0.0f);
  eval.InMVScaleX = GetF(game, NVSDK_NGX_Parameter_MV_Scale_X, 1.0f);
  eval.InMVScaleY = GetF(game, NVSDK_NGX_Parameter_MV_Scale_Y, 1.0f);
  eval.InPreExposure = pre_exposure;
  eval.InExposureScale = 1.0f;  // RR takes pre-exposure only. Do not forward the SR exposure control.
  // Some builds leave this optional input at zero. NGX uses the time to turn velocity into speed.
  const float game_ms = GetF(game, NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, 0.0f);
  eval.InFrameTimeDeltaInMsec = game_ms == 0.0f ? measured_frame_ms : game_ms;
  if (!std::isfinite(eval.InMVScaleX) || !std::isfinite(eval.InMVScaleY) || eval.InMVScaleX == 0.0f ||
      eval.InMVScaleY == 0.0f || !(std::fabs(eval.InJitterOffsetX) <= 1.0f && std::fabs(eval.InJitterOffsetY) <= 1.0f))
    return Fallback("invalid motion scale or pixel jitter");
  if (!std::isfinite(pre_exposure) || pre_exposure <= 0.0f || !std::isfinite(eval.InFrameTimeDeltaInMsec) ||
      eval.InFrameTimeDeltaInMsec < 0.0f)
    return Fallback("invalid scene exposure or frame time");
  if (!SizeStays(key)) return Fallback("the render size is changing");
  if (!EnsureFeature(list, key)) return Fallback("no Ray Reconstruction feature");
  uint32_t set = 0;
  std::string why;
  if (!RunGuides(list, output, static_cast<uint32_t>(color_desc.Width), color_desc.Height, width, height, *matrices,
                 &set, &why))
    return Fallback(why);
  // The colour before the game's motion blur, where there was one: that blur is made of the picture below instead. It
  // draws our ray tracing's noise out into streaks, which Ray Reconstruction would keep as picture.
  bool blur_after = false;
  if (auto& link = ff7r::links::BeforeMotionBlur();
      g_motion_blur_after.load() && color_desc.Width == width && color_desc.Height == height &&
      eval.InOutputSubrectBase.X == 0 && eval.InOutputSubrectBase.Y == 0 && link.Find() == ff7r::links::Found::kYes) {
    auto* const sharp = static_cast<ID3D12Resource*>(link.fn(list, color));
    blur_after = sharp != nullptr;
    if (blur_after) color = sharp;
  }
  {
    static int lines = 0;
    static bool given = false;
    if (blur_after != given && lines < 12) {
      ++lines;
      Log(0, blur_after ? "Ray Reconstruction: the colour before the game's motion blur, that blur after it "
                          "(FF7RebirthRayTracing)."
                        : "Ray Reconstruction: the game's own colour (no motion blur this frame).");
    }
    given = blur_after;
  }
  // (After the guides, which Ray Reconstruction's own state follows: this call leaves the list with another.)
  if (auto& shown = ff7r::links::SceneShown();
      eval.InDepthSubrectBase.X == 0 && eval.InDepthSubrectBase.Y == 0 && shown.Find() == ff7r::links::Found::kYes)
    shown.fn(list, color, depth, width, height, pre_exposure);

  float world_to_view[16], view_to_clip[16];
  memcpy(world_to_view, matrices->world_to_view, sizeof(world_to_view));
  memcpy(view_to_clip, matrices->view_to_clip, sizeof(view_to_clip));
  eval.pInDiffuseAlbedo = g_pass.textures[0].Get();
  eval.pInSpecularAlbedo = g_pass.textures[1].Get();
  eval.pInNormals = g_pass.textures[2].Get();  // the roughness in .w (NVSDK_NGX_DLSS_Roughness_Mode_Packed)
  eval.pInColor = color;
  eval.pInOutput = output;
  eval.pInDepth = depth;
  eval.pInMotionVectors = motion;
  eval.InRenderSubrectDimensions = {width, height};
  View& view = g_views[g_view];
  eval.InReset = (game_reset || g_reset_next || view.reset) ? 1 : 0;
  {
    // Each history reset the game asks for (its camera cuts: rare), a line as a run of them starts and one as it ends
    // when it lasted more than a frame (FF7RebirthRayTracing, 2026-12-06: whether the pause menu's end is one).
    static uint64_t run = 0;
    if (game_reset && run++ == 0) {
      Log(0, "Ray Reconstruction: the game reset its history (a camera cut).");
    } else if (!game_reset && run > 0) {
      if (run > 1) Log(0, "Ray Reconstruction: the game's history resets ran " + std::to_string(run) + " frames.");
      run = 0;
    }
  }
  eval.pInWorldToViewMatrix = world_to_view;
  eval.pInViewToClipMatrix = view_to_clip;
  // The specular hit distance from our ray tracing's reflections, with the matrices above (NVIDIA's guide, 3.4.9).
  ID3D12Resource* const hit_distance =
      g_test_hit_distance_used.load() ? g_test_hit_distance.load() : RayTracingHitDistance();
  eval.pInSpecularHitDistance = hit_distance;
  static bool hit_distance_given = false;
  if ((hit_distance != nullptr) != hit_distance_given) {
    hit_distance_given = hit_distance != nullptr;
    Log(0, hit_distance_given ? "Ray Reconstruction: the specular hit distance from FF7RebirthRayTracing's reflections."
                              : "Ray Reconstruction: no specular hit distance.");
  }
  // The colour before the soft edges as the colour before transparency (RayReconstructionTransparencyGuide): what they
  // blend over the scene is then a transparency over a surface whose history Ray Reconstruction keeps. A line when it
  // starts or stops being given, with why (the first 60).
  const char* no_guide = "switched off";
  ID3D12Resource* const before = g_transparency_guide.load() ? ColorBeforeSoftEdges(color, &no_guide) : nullptr;
  eval.pInColorBeforeTransparency = before;
  {
    static const char* said = nullptr;
    static int lines = 0;
    const char* now = before != nullptr ? "" : no_guide;
    if (now != said && lines < 60) {
      ++lines;
      Log(0,
          before != nullptr
              ? "Ray Reconstruction: the colour before the Vegetation and Hair Fix's soft edges as the colour before "
                "transparency."
              : std::string("Ray Reconstruction: no colour before transparency (") + no_guide + ").");
    }
    said = now;
  }
  // The game's subsurface pass's change of each pixel as the screen-space subsurface scattering guide
  // (RayReconstructionSubsurfaceGuide; NVIDIA's guide, 3.4.12): that pass blurs skin's light before this evaluation,
  // which turns the one-sample noise of our ray tracing there into soft blotches that Ray Reconstruction would keep as
  // picture (worst right after a camera cut, with no history to average them). A line when it starts or stops being
  // given (the first 20: it stops whenever no skin is on screen).
  ID3D12Resource* subsurface = g_subsurface_guide.load() ? RayTracingSubsurfaceGuide() : nullptr;
  if (subsurface != nullptr) {
    const D3D12_RESOURCE_DESC guide_desc = subsurface->GetDesc();
    if (guide_desc.Width != color_desc.Width || guide_desc.Height != color_desc.Height) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        Log(1, "Ray Reconstruction: the subsurface guide is " + std::to_string(guide_desc.Width) + "x" +
                   std::to_string(guide_desc.Height) + ", the colour " + std::to_string(color_desc.Width) + "x" +
                   std::to_string(color_desc.Height) + ": not given.");
      }
      subsurface = nullptr;
    }
  }
  eval.pInScreenSpaceSubsurfaceScatteringGuide = subsurface;
  {
    static bool given = false;
    static int lines = 0;
    if ((subsurface != nullptr) != given && lines < 20) {
      ++lines;
      Log(0, subsurface != nullptr ? "Ray Reconstruction: the subsurface guide from FF7RebirthRayTracing (what the "
                                     "game's subsurface pass changed)."
                                   : "Ray Reconstruction: no subsurface guide.");
    }
    given = subsurface != nullptr;
  }
  // What the game's own blurs changed of each pixel (RayReconstructionBlurGuide; NVIDIA's guide, 3.4.13): a cutscene's
  // depth of field and the motion blur (where it is not made after it, above) come before this evaluation and spread
  // our ray tracing's noise in shapes that Ray Reconstruction would keep as picture (docs/ray-reconstruction.md, "The
  // blur guide").
  ID3D12Resource* blur = nullptr;
  if (auto& link = ff7r::links::BlurGuide(); g_blur_guide.load() && link.Find() == ff7r::links::Found::kYes)
    blur = static_cast<ID3D12Resource*>(link.fn(list, color));
  eval.pInDepthOfFieldGuide = blur;
  {
    static int lines = 0;
    static bool given = false;
    if ((blur != nullptr) != given && lines < 12) {
      ++lines;
      Log(0, blur != nullptr ? "Ray Reconstruction: the blur guide from FF7RebirthRayTracing (what the game's depth of "
                               "field and motion blur changed)."
                             : "Ray Reconstruction: no blur guide (no blur this frame).");
    }
    given = blur != nullptr;
  }
  const NVSDK_NGX_Result result = NGX_D3D12_EVALUATE_DLSSD_EXT(list, view.feature, g_params, &eval);
  if (NVSDK_NGX_FAILED(result)) return Fallback("Ray Reconstruction's evaluation failed " + Hex(result));

  const int guide = g_guide_view;
  if (guide != 0) ShowGuide(list, output, set, width, height, guide, color, before, guide == 8 ? blur : subsurface);
  else if (blur_after) ff7r::links::MotionBlur().fn(list, output, key.out_width, key.out_height);
  if (g_ran++ == 0) {
    char line[280];
    snprintf(line, sizeof(line),
             "Ray Reconstruction: first evaluation, render %ux%u in %llux%u, pre-exposure %g, exposure scale %g, "
             "motion scale (%g, %g), jitter (%g, %g) px, frame %g ms",
             width, height, static_cast<unsigned long long>(color_desc.Width), color_desc.Height, eval.InPreExposure,
             eval.InExposureScale, eval.InMVScaleX, eval.InMVScaleY, eval.InJitterOffsetX, eval.InJitterOffsetY,
             eval.InFrameTimeDeltaInMsec);
    Log(0, line);
  }
  if (game_ms == 0.0f && measured_frame_ms > 0.0f) ++g_timed;
  if (camera_now) ++g_own_camera;
  // A format change can happen for just one frame. Count accepted guides even after the transition log fills.
  if (before != nullptr) {
    if (color_desc.Format == DXGI_FORMAT_R11G11B10_FLOAT) ++g_before_packed;
    if (color_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) ++g_before_wide;
  }
  if (g_ran == 180 || g_ran % 1800 == 0) {
    char timing[280];
    snprintf(timing, sizeof(timing),
             "Ray Reconstruction: %llu of %llu evaluations used measured frame time, %llu their own frame's camera. "
             "Latest %.3f ms, %ux%u, pre-exposure %g, motion scale (%g, %g).",
             static_cast<unsigned long long>(g_timed), static_cast<unsigned long long>(g_ran),
             static_cast<unsigned long long>(g_own_camera), eval.InFrameTimeDeltaInMsec, width, height,
             eval.InPreExposure, eval.InMVScaleX, eval.InMVScaleY);
    Log(0, timing);
    Log(0, "Ray Reconstruction: transparency inputs in " + std::to_string(g_ran) + " evaluations: packed " +
               std::to_string(g_before_packed) + ", RGBA16F " + std::to_string(g_before_wide) +
               ". DLSS fallbacks since start: " + std::to_string(g_fallbacks) + ".");
  }
  g_reset_next = false;
  view.reset = false;
  view.frames = eval.InReset != 0 ? 1 : view.frames + 1;
  view.camera = *matrices;
  char status[160];
  snprintf(status, sizeof(status), "running: %ux%u -> %ux%u, %llu frames, %llu left to the game's DLSS", width, height,
           key.out_width, key.out_height, static_cast<unsigned long long>(g_ran),
           static_cast<unsigned long long>(g_fallbacks));
  g_status = status;
  if (!g_last_fallback.empty()) g_status += " (last: " + g_last_fallback + ")";
  return true;
}

void OnGameCreate() {
  g_game_recreated = true;
}

void SetTestHitDistance(bool use, ID3D12Resource* texture) {
  g_test_hit_distance = texture;
  g_test_hit_distance_used = use;
}

std::string Status() {
  std::lock_guard lock(g_mutex);
  const View& view = g_views[g_view];
  if (!g_wanted || !view.feature) return g_status;
  return g_status + " | " + view.request;
}

std::string WhyNot() {
  if (!g_wanted) return "NPC Motion has it off (its RayReconstruction setting, key or overlay)";
  std::lock_guard lock(g_mutex);
  if (g_unavailable) return "it is " + g_status;
  if (!g_last_fallback.empty()) return "its frames go to the game's DLSS (the last because: " + g_last_fallback + ")";
  return "it has made no evaluation yet";
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  ReleaseRetired(true);
  for (View& v : g_views) {
    if (v.feature != nullptr && g_ngx.release != nullptr) g_ngx.release(v.feature);
    v = View();
  }
  g_view = 0;
  g_in_cut = false;
  if (g_params != nullptr && g_ngx.destroy != nullptr) g_ngx.destroy(g_params);
  g_params = nullptr;
  g_pass = Pass();
  std::lock_guard gbuffer_lock(g_gbuffer_mutex);
  for (int i = 0; i < 3; ++i) {
    if (g_gbuffer[i] != nullptr) g_gbuffer[i]->Release();
    g_gbuffer[i] = nullptr;
    g_tracked[i] = nullptr;
  }
}

}  // namespace npcmotion::rr

// For FF7RebirthRayTracing's capture step toggle `cut` (tests): Ray Reconstruction's history anew at its next
// evaluation, as after a camera cut of the game's.
extern "C" __declspec(dllexport) void FF7NM_TestCut() {
  npcmotion::rr::ResetHistory();
}
static_assert(std::is_same_v<decltype(&FF7NM_TestCut), ff7r::links::TestCutFn>);

// For FF7RebirthRayTracing's log line when its lighting stays off: why Ray Reconstruction does not run.
extern "C" __declspec(dllexport) void FF7NM_RayReconstructionWhyNot(char* text, int size) {
  if (text == nullptr || size <= 0) return;
  snprintf(text, static_cast<size_t>(size), "%s", npcmotion::rr::WhyNot().c_str());
}
static_assert(std::is_same_v<decltype(&FF7NM_RayReconstructionWhyNot), ff7r::links::RayReconstructionWhyNotFn>);
