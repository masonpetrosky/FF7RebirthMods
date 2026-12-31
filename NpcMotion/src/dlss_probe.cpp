// SPDX-License-Identifier: MIT

#include "dlss_probe.hpp"

#include <windows.h>
#include <d3d12.h>
#include <share.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/background.hpp"
#include "common/links.hpp"
#include "dlss_models.hpp"
#include "library_version.hpp"
#include "ray_reconstruction.hpp"
#include "sr_hints.hpp"

struct ID3D11Resource;

namespace npcmotion::dlss_probe {
namespace {

// NGX's parameter block, as declared in the DLSS SDK (nvsdk_ngx_params.h); the method order defines the vtable.
struct NgxParameter {
  virtual void Set(const char* name, unsigned long long value) = 0;
  virtual void Set(const char* name, float value) = 0;
  virtual void Set(const char* name, double value) = 0;
  virtual void Set(const char* name, unsigned int value) = 0;
  virtual void Set(const char* name, int value) = 0;
  virtual void Set(const char* name, ID3D11Resource* value) = 0;
  virtual void Set(const char* name, ID3D12Resource* value) = 0;
  virtual void Set(const char* name, void* value) = 0;
  virtual int Get(const char* name, unsigned long long* value) const = 0;
  virtual int Get(const char* name, float* value) const = 0;
  virtual int Get(const char* name, double* value) const = 0;
  virtual int Get(const char* name, unsigned int* value) const = 0;
  virtual int Get(const char* name, int* value) const = 0;
  virtual int Get(const char* name, ID3D11Resource** value) const = 0;
  virtual int Get(const char* name, ID3D12Resource** value) const = 0;
  virtual int Get(const char* name, void** value) const = 0;
  virtual void Reset() = 0;
};
constexpr int kNgxSuccess = 1;

using CreateFeatureFn = int (*)(ID3D12GraphicsCommandList*, int feature, NgxParameter*, void** handle);
using EvaluateFeatureFn = int (*)(ID3D12GraphicsCommandList*, const void* handle, const NgxParameter*, void* callback);

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_logging{false};
std::atomic<bool> g_pass_pre_exposure{false};
std::filesystem::path g_log_path;
std::mutex g_log_mutex;
FILE* g_log = nullptr;
std::atomic<bool> g_installed{false};
std::string g_status = "waiting for NGX";
CreateFeatureFn g_create = nullptr;
EvaluateFeatureFn g_evaluate = nullptr;
std::atomic<uint32_t> g_armed{0};
std::atomic<uint64_t> g_present{0};
std::atomic<uint64_t> g_evaluations{0};
std::atomic<uint64_t> g_pre_exposure_passed{0};
std::atomic<uint64_t> g_pre_exposure_earlier{0};  // of those, a value read in an earlier frame
// The previous evaluation was Ray Reconstruction's: the game's super resolution kept no history meanwhile.
std::atomic<bool> g_rr_ran_last{false};
// Ray Reconstruction's evaluations so far (FF7NM_RayReconstructionRuns).
std::atomic<unsigned long long> g_rr_evaluations{0};
// The game's camera cuts (FF7NM_CameraCuts): runs of evaluations with its history reset, counted at each run's first.
std::atomic<unsigned long long> g_camera_cuts{0};
std::atomic<bool> g_in_cut{false};  // the latest evaluation had the game's history reset (FF7NM_InCameraCut)
const int32_t* g_taa_samples = nullptr;
const int32_t* g_taa_method = nullptr;

// The last Views read at skinned draws. An evaluation finds its own frame's by the jitter the game gives it, which is
// the View's to four decimals (View_TemporalAAParams.zw; all 204 evaluations of two of this probe's logs). A frame's
// draws are recorded on other threads, perhaps before the evaluation of the frame before it, and with frame generation
// a present comes at any point of that, so neither tells whose the latest View is.
struct KeptView {
  ViewValues values;
  uint64_t evaluations = 0;  // those before it was read
};
constexpr uint64_t kKeptViews = 8;
std::mutex g_view_mutex;
KeptView g_views[kKeptViews];
uint64_t g_views_read = 0;  // the latest is g_views[(g_views_read - 1) % kKeptViews]
std::atomic<uint64_t> g_view_failures[static_cast<int>(ViewFailure::kCount)];

// Jitter positions of recent evaluations (rounded to 1/1000 px), to estimate the sequence length.
std::mutex g_history_mutex;
std::vector<std::pair<int, int>> g_history;

// What the game's DLSS calls used, for the overlay: sizes packed as width << 16 | height, the quality mode
// (NVSDK_NGX_PerfQuality_Value) of the evaluation's parameters and of the latest creation the hooks saw.
std::atomic<uint32_t> g_mode_render{0}, g_mode_created{0}, g_mode_output{0};
std::atomic<int> g_mode_quality{-1}, g_created_quality{-1};
std::atomic<int> g_sr_setting{dlss_models::kAuto}, g_last_sr_hint{-2};
std::atomic<uint64_t> g_sr_library{0};  // the library's version at that creation (0 = not known, or not asked)

void Write(const char* text) {
  if (!g_logging) return;
  ff7r::Background().Post([line = std::string(text)] {
    std::lock_guard lock(g_log_mutex);
    if (!g_logging) return;
    if (g_log == nullptr) g_log = _wfsopen(g_log_path.c_str(), L"a", _SH_DENYNO);  // readable while the game runs
    if (g_log == nullptr) return;
    fputs(line.c_str(), g_log);
    fputc('\n', g_log);
    fflush(g_log);
  });
}

float GetF(const NgxParameter* p, const char* name, float fallback = NAN) {
  float v = 0;
  return p->Get(name, &v) == kNgxSuccess ? v : fallback;
}

long long GetU(const NgxParameter* p, const char* name) {
  unsigned int v = 0;
  return p->Get(name, &v) == kNgxSuccess ? static_cast<long long>(v) : -1;
}

long long GetI(const NgxParameter* p, const char* name) {
  int v = 0;
  return p->Get(name, &v) == kNgxSuccess ? v : -1;
}

std::string Resource(const NgxParameter* p, const char* name) {
  ID3D12Resource* r = nullptr;
  if (p->Get(name, &r) != kNgxSuccess || r == nullptr) return std::string(name) + "=none";
  const D3D12_RESOURCE_DESC d = r->GetDesc();
  char buf[160];
  snprintf(buf, sizeof(buf), "%s=%llux%u fmt%d", name, static_cast<unsigned long long>(d.Width), d.Height,
           static_cast<int>(d.Format));
  return buf;
}

std::string CreateFlags(long long flags) {
  if (flags < 0) return "?";
  static const char* kNames[] = {"IsHDR",     "MVLowRes",     "MVJittered",   "DepthInverted",
                                 "Reserved0", "DoSharpening", "AutoExposure", "AlphaUpscaling"};
  std::string out;
  for (int i = 0; i < 8; ++i)
    if (flags & (1ll << i)) out += std::string(out.empty() ? "" : "|") + kNames[i];
  return out.empty() ? "none" : out;
}

uint32_t PackSize(long long w, long long h) {
  return w > 0 && h > 0 && w < 65536 && h < 65536 ? static_cast<uint32_t>(w << 16 | h) : 0;
}

int CreateFeatureHook(ID3D12GraphicsCommandList* list, int feature, NgxParameter* p, void** handle) {
  if (feature != kSuperSampling || !p || !list) return g_create(list, feature, p, handle);
  const int setting = g_sr_setting.load();
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (setting == dlss_models::kAuto) list->GetDevice(IID_PPV_ARGS(&device));
  // (NGX has its library loaded by then: the game has asked it for the mode's render size)
  const LoadedLibrary library = setting == 0 ? LoadedLibrary{} : FindLoadedLibrary(kSuperResolutionFiles);
  const int hint = SrRequest(setting, dlss_models::PreferK(device.Get()), library.version);
  const SrHints scoped(feature, p, hint);
  const int result = g_create(list, feature, p, handle);
  if (result == kNgxSuccess) {
    g_last_sr_hint = hint;
    g_sr_library = library.version;
    g_created_quality = static_cast<int>(GetI(p, "PerfQualityValue"));
    npcmotion::rr::OnGameCreate();
  }
  char line[1024];
  snprintf(line, sizeof(line),
           "create feature=%d result=0x%X handle=%p frame=%llu render=%lldx%lld out=%lldx%lld quality=%lld "
           "flags=%s (%lld) enable_output_subrects=%lld sr_setting=%d app_hint=%d hints=%lld/%lld/%lld/%lld/%lld/%lld",
           feature, result, handle ? *handle : nullptr, static_cast<unsigned long long>(g_present.load()),
           GetU(p, "Width"), GetU(p, "Height"), GetU(p, "OutWidth"), GetU(p, "OutHeight"), GetI(p, "PerfQualityValue"),
           CreateFlags(GetI(p, "DLSS.Feature.Create.Flags")).c_str(), GetI(p, "DLSS.Feature.Create.Flags"),
           GetI(p, "DLSS.Enable.Output.Subrects"), setting, hint, GetU(p, kSrKeys[0]), GetU(p, kSrKeys[1]),
           GetU(p, kSrKeys[2]), GetU(p, kSrKeys[3]), GetU(p, kSrKeys[4]), GetU(p, kSrKeys[5]));
  Write(line);
  return result;
}

// The View of evaluation `n`'s own frame (true), else the latest one read (false; with none read, empty values).
bool ViewOf(uint64_t n, float jitter_x, float jitter_y, ViewValues* view) {
  // A jitter comes back after eight frames at the earliest. (Three: its draws' lists may be two evaluations ahead.)
  constexpr uint64_t kEvaluationsBack = 3;
  constexpr float kSame = 1e-4f;  // pixels
  std::lock_guard lock(g_view_mutex);
  const uint64_t kept = std::min(g_views_read, kKeptViews);
  for (uint64_t back = 1; back <= kept; ++back) {
    const KeptView& v = g_views[(g_views_read - back) % kKeptViews];
    if (n - v.evaluations > kEvaluationsBack) break;
    if (!(std::abs(v.values.taa_params[2] - jitter_x) <= kSame && std::abs(v.values.taa_params[3] - jitter_y) <= kSame))
      continue;
    *view = v.values;
    return true;
  }
  if (kept != 0) *view = g_views[(g_views_read - 1) % kKeptViews].values;
  return false;
}

// The time since the evaluation before this one, in ms: the frame's, which the game does not pass. 0 for the first one
// and after a second or more without any (loading). Until 2026-12-25 the time between two presents, which with frame
// generation is a half to a sixth of a frame's, or less.
float FrameTime() {
  using Clock = std::chrono::steady_clock;
  static std::atomic<Clock::rep> last{0};
  const Clock::duration now = Clock::now().time_since_epoch();
  const Clock::duration before(last.exchange(now.count()));
  if (before.count() == 0) return 0.0f;
  const float ms = std::chrono::duration<float, std::milli>(now - before).count();
  return ms > 0.0f && ms < 1000.0f ? ms : 0.0f;
}

int EvaluateGame(ID3D12GraphicsCommandList* list, const void* handle, const NgxParameter* p, void* callback, uint64_t n,
                 const ViewValues& view, bool view_now, float game_pre_exposure);

int EvaluateFeatureHook(ID3D12GraphicsCommandList* list, const void* handle, const NgxParameter* p, void* callback) {
  const uint64_t n = ++g_evaluations;
  const float frame_ms = FrameTime();
  {
    int reset = 0;
    p->Get("Reset", &reset);
    if (reset != 0 && !g_in_cut.load()) g_camera_cuts.fetch_add(1);
    g_in_cut = reset != 0;
  }
  // The parameter block keeps the creation's values (size, mode) next to the evaluation's: sampled for the overlay.
  if (n % 30 == 1) {
    g_mode_render =
        PackSize(GetU(p, "DLSS.Render.Subrect.Dimensions.Width"), GetU(p, "DLSS.Render.Subrect.Dimensions.Height"));
    g_mode_created = PackSize(GetU(p, "Width"), GetU(p, "Height"));
    g_mode_output = PackSize(GetU(p, "OutWidth"), GetU(p, "OutHeight"));
    g_mode_quality = static_cast<int>(GetI(p, "PerfQualityValue"));
  }
  ViewValues view;
  const bool view_now = ViewOf(n, GetF(p, "Jitter.Offset.X"), GetF(p, "Jitter.Offset.Y"), &view);
  const float game_pre_exposure = GetF(p, "DLSS.Pre.Exposure");
  // The game passes a pre-exposure of 1 although Unreal pre-exposes the scene colour (View.PreExposure). A frame
  // without a character draw before the evaluation gets the latest value read: going back to the game's 1 would make
  // the value DLSS sees jump between frames (0.0002 against 1 in Kalm).
  if (g_pass_pre_exposure && view.pre_exposure > 0) {
    const_cast<NgxParameter*>(p)->Set("DLSS.Pre.Exposure", view.pre_exposure);
    ++g_pre_exposure_passed;
    if (!view_now) ++g_pre_exposure_earlier;
  }
  // Ray Reconstruction in place of the game's super resolution, with the same inputs (ray_reconstruction.hpp).
  if (npcmotion::rr::wanted()) {
    npcmotion::rr::Matrices matrices;
    memcpy(matrices.world_to_view, view.world_to_view, sizeof(matrices.world_to_view));
    memcpy(matrices.view_to_clip, view.view_to_clip, sizeof(matrices.view_to_clip));
    matrices.world_time = view.world_time;
    if (npcmotion::rr::Evaluate(list, reinterpret_cast<NVSDK_NGX_Parameter*>(const_cast<NgxParameter*>(p)),
                                GetF(p, "DLSS.Pre.Exposure", 1.0f), view.has_matrices ? &matrices : nullptr, view_now,
                                frame_ms)) {
      g_rr_ran_last = true;
      g_rr_evaluations.fetch_add(1, std::memory_order_relaxed);
      return kNgxSuccess;
    }
  }
  // Back from Ray Reconstruction: the game's super resolution starts its history anew, for this evaluation only.
  if (g_rr_ran_last.exchange(false)) {
    int game_reset = 0;
    p->Get("Reset", &game_reset);
    const_cast<NgxParameter*>(p)->Set("Reset", 1);
    const int result = EvaluateGame(list, handle, p, callback, n, view, view_now, game_pre_exposure);
    const_cast<NgxParameter*>(p)->Set("Reset", game_reset);
    return result;
  }
  return EvaluateGame(list, handle, p, callback, n, view, view_now, game_pre_exposure);
}

// The game's evaluation, logged in full while the probe is armed.
int EvaluateGame(ID3D12GraphicsCommandList* list, const void* handle, const NgxParameter* p, void* callback, uint64_t n,
                 const ViewValues& view, bool view_now, float game_pre_exposure) {
  if (!g_logging) return g_evaluate(list, handle, p, callback);

  const float jx = GetF(p, "Jitter.Offset.X"), jy = GetF(p, "Jitter.Offset.Y");
  size_t distinct = 0, window = 0;
  {
    std::lock_guard lock(g_history_mutex);
    g_history.emplace_back(static_cast<int>(std::lround(jx * 1000)), static_cast<int>(std::lround(jy * 1000)));
    if (g_history.size() > 256) g_history.erase(g_history.begin());
    distinct = std::set<std::pair<int, int>>(g_history.begin(), g_history.end()).size();
    window = g_history.size();
  }
  uint32_t armed = g_armed.load();
  while (armed > 0 && !g_armed.compare_exchange_weak(armed, armed - 1)) {
  }
  if (armed > 0) {
    const long long rw = GetU(p, "DLSS.Render.Subrect.Dimensions.Width");
    const long long rh = GetU(p, "DLSS.Render.Subrect.Dimensions.Height");
    const double w = rw > 0 ? static_cast<double>(rw) : 1.0, h = rh > 0 ? static_cast<double>(rh) : 1.0;
    char line[2560];
    snprintf(
        line, sizeof(line),
        "eval #%llu frame=%u handle=%p jitter=(%.4f,%.4f) view_now=%d proj_jitter_px=(%.4f,%.4f) "
        "prev=(%.4f,%.4f) taa_params=(%.0f,%.0f,%.4f,%.4f) mip_bias=%.3f texture_bias=%.3f "
        "view_pre_exposure=%.6g "
        "game_pre_exposure=%.6g passed_pre_exposure=%.6g cvars samples=%d method=%d view_failures=%llu/%llu/%llu/%llu "
        "mv_scale=(%.4f,%.4f) reset=%lld render_subrect=%lldx%lld size=%lldx%lld out=%lldx%lld sharpness=%.3f "
        "exposure_scale=%.4f dt_ms=%.3f flags=%s %s %s %s %s %s %s distinct_jitter=%zu/%zu",
        static_cast<unsigned long long>(n), view.frame, handle, jx, jy, view_now ? 1 : 0, view.jitter[0] * w / 2,
        view.jitter[1] * h / 2, view.jitter[2] * w / 2, view.jitter[3] * h / 2, view.taa_params[0], view.taa_params[1],
        view.taa_params[2], view.taa_params[3], view.mip_bias, view.sampler_bias[1], view.pre_exposure,
        game_pre_exposure, GetF(p, "DLSS.Pre.Exposure"), g_taa_samples ? *g_taa_samples : -1,
        g_taa_method ? *g_taa_method : -1, static_cast<unsigned long long>(g_view_failures[0].load()),
        static_cast<unsigned long long>(g_view_failures[1].load()),
        static_cast<unsigned long long>(g_view_failures[2].load()),
        static_cast<unsigned long long>(g_view_failures[3].load()), GetF(p, "MV.Scale.X"), GetF(p, "MV.Scale.Y"),
        GetI(p, "Reset"), rw, rh, GetU(p, "Width"), GetU(p, "Height"), GetU(p, "OutWidth"), GetU(p, "OutHeight"),
        GetF(p, "Sharpness"), GetF(p, "DLSS.Exposure.Scale"), GetF(p, "FrameTimeDeltaInMsec"),
        CreateFlags(GetI(p, "DLSS.Feature.Create.Flags")).c_str(), Resource(p, "Color").c_str(),
        Resource(p, "Output").c_str(), Resource(p, "MotionVectors").c_str(), Resource(p, "Depth").c_str(),
        Resource(p, "ExposureTexture").c_str(), Resource(p, "DLSS.Input.Bias.Current.Color.Mask").c_str(), distinct,
        window);
    Write(line);
  }
  return g_evaluate(list, handle, p, callback);
}

// Swaps every pointer to `target` in the executable's writable sections; returns how many were replaced.
int SwapPointers(void* target, void* replacement) {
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

void Initialize(const std::filesystem::path& log_path, bool pass_pre_exposure) {
  g_log_path = log_path;
  g_logging = !log_path.empty();
  g_pass_pre_exposure = pass_pre_exposure;
  g_enabled = true;
  Write("---- probe started");
}

void Shutdown() {
  if (g_create != nullptr) SwapPointers(reinterpret_cast<void*>(&CreateFeatureHook), reinterpret_cast<void*>(g_create));
  if (g_evaluate != nullptr)
    SwapPointers(reinterpret_cast<void*>(&EvaluateFeatureHook), reinterpret_cast<void*>(g_evaluate));
  std::lock_guard lock(g_log_mutex);
  g_logging = false;
  if (g_log != nullptr) fclose(g_log);
  g_log = nullptr;
}

void SetSrPreset(int setting) {
  g_sr_setting = dlss_models::SrSetting(setting);
}

int SrPreset() {
  return g_sr_setting.load();
}

bool enabled() {
  return g_enabled;
}
bool logging() {
  return g_logging;
}

void OnPresent(uint64_t present) {
  g_present = present;
  if (!g_enabled || g_installed) return;
  HMODULE ngx = GetModuleHandleW(L"_nvngx.dll");
  if (ngx == nullptr) return;
  // The small splash swap chain can present before NGX init. Retry on the next
  // present so the first real SR feature sees its hint. Back off quickly if NGX
  // is still unavailable, since each search reads about 40 MB.
  static int tries = 0;
  static uint64_t last_try = 0;
  const uint64_t interval = tries <= 1 ? 1 : tries == 2 ? 4 : tries == 3 ? 16 : 120;
  if (last_try != 0 && present - last_try < interval) return;
  last_try = present;
  if (++tries > 30) {
    g_status = "the game's NGX pointers were not found";
    Write(g_status.c_str());
    g_installed = true;
    return;
  }
  auto* const create = reinterpret_cast<void*>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_CreateFeature"));
  auto* const evaluate = reinterpret_cast<void*>(GetProcAddress(ngx, "NVSDK_NGX_D3D12_EvaluateFeature"));
  if (create == nullptr || evaluate == nullptr) {
    g_status = "NGX exports not found";
    g_installed = true;
    return;
  }
  g_create = reinterpret_cast<CreateFeatureFn>(create);
  g_evaluate = reinterpret_cast<EvaluateFeatureFn>(evaluate);
  const int creates = SwapPointers(create, reinterpret_cast<void*>(&CreateFeatureHook));
  const int evaluates = SwapPointers(evaluate, reinterpret_cast<void*>(&EvaluateFeatureHook));
  if (evaluates == 0) {
    // NGX may not be initialised yet (the pointers are resolved at NVSDK_NGX_D3D12_Init): try again later.
    g_status = "waiting for the game's NGX pointers";
    if (creates != 0) SwapPointers(reinterpret_cast<void*>(&CreateFeatureHook), create);
    return;
  }
  char line[160];
  snprintf(line, sizeof(line), "hooked at present %llu: %d CreateFeature and %d EvaluateFeature pointers",
           static_cast<unsigned long long>(present), creates, evaluates);
  Write(line);
  g_status = line;
  g_installed = true;
  if (g_logging) Arm(60);
}

void Arm(uint32_t evaluations) {
  g_armed = evaluations;
  char line[96];
  snprintf(line, sizeof(line), "---- logging %u evaluations from present %llu", evaluations,
           static_cast<unsigned long long>(g_present.load()));
  Write(line);
}

void SetViewValues(const ViewValues& values) {
  std::lock_guard lock(g_view_mutex);
  g_views[g_views_read++ % kKeptViews] = {values, g_evaluations.load()};
}

bool HasViewValues(uint32_t frame, const float (&taa_params)[4]) {
  std::lock_guard lock(g_view_mutex);
  const uint64_t kept = std::min(g_views_read, kKeptViews);
  return std::any_of(g_views, g_views + kept, [&](const KeptView& v) {
    return v.values.frame == frame && memcmp(v.values.taa_params, taa_params, sizeof(taa_params)) == 0;
  });
}

ViewValues LatestViewValues() {
  std::lock_guard lock(g_view_mutex);
  return g_views_read != 0 ? g_views[(g_views_read - 1) % kKeptViews].values : ViewValues{};
}

uint64_t Evaluations() {
  return g_evaluations.load(std::memory_order_relaxed);
}

void CountViewFailure(ViewFailure reason) {
  ++g_view_failures[static_cast<int>(reason)];
}

void SetConsoleVariables(const int32_t* temporal_aa_samples, const int32_t* temporal_aa_method) {
  g_taa_samples = temporal_aa_samples;
  g_taa_method = temporal_aa_method;
}

void SetPassPreExposure(bool pass) {
  g_pass_pre_exposure = pass;
}
bool pass_pre_exposure() {
  return g_pass_pre_exposure;
}

std::string Status() {
  uint64_t views;
  {
    std::lock_guard lock(g_view_mutex);
    views = g_views_read;
  }
  char extra[240];
  snprintf(extra, sizeof(extra),
           "; View values read %llu times (pre-exposure %g); pre-exposure passed %llu times (%llu with an earlier "
           "frame's value)",
           static_cast<unsigned long long>(views), LatestViewValues().pre_exposure,
           static_cast<unsigned long long>(g_pre_exposure_passed.load()),
           static_cast<unsigned long long>(g_pre_exposure_earlier.load()));
  return g_status + extra;
}

std::string Mode() {
  const uint32_t render = g_mode_render, created = g_mode_created, output = g_mode_output;
  if (render == 0) return "no DLSS evaluation seen yet";
  static const char* kNames[] = {"Performance", "Balanced", "Quality", "Ultra Performance", "Ultra Quality", "DLAA"};
  int quality = g_mode_quality;
  if (quality < 0 || quality > 5) quality = g_created_quality;
  const char* name = quality >= 0 && quality <= 5 ? kNames[quality] : "mode not readable";
  char text[200];
  snprintf(text, sizeof(text), "%s: render %ux%u -> %ux%u (feature created for %ux%u)", name, render >> 16,
           render & 0xFFFF, output >> 16, output & 0xFFFF, created >> 16, created & 0xFFFF);
  const int hint = g_last_sr_hint.load();
  if (npcmotion::rr::wanted()) return text;
  if (hint < kPreserveGame) return std::string(text) + ", SR preset pending feature creation";
  if (hint == kPreserveGame) return std::string(text) + ", game SR hints";
  const uint64_t library = g_sr_library.load();
  const std::string from = library == 0 ? "" : " from DLSS " + VersionText(library);
  if (hint == 0) return std::string(text) + ", SR requested NVIDIA's default" + from;
  return std::string(text) + ", SR requested " + char('A' + hint - 1) + from;
}

}  // namespace npcmotion::dlss_probe

// For FF7RebirthRayTracing (its docs/plan.md, "The world's light kept through the menu"), read each present: how many
// camera cuts the game has made, a cut being a run of DLSS evaluations with the game's history reset (the pause menu's
// opening is one, its close another), counted as the first of each run is evaluated. 0 until the DLSS hook is in.
extern "C" __declspec(dllexport) unsigned long long FF7NM_CameraCuts() {
  return npcmotion::dlss_probe::g_camera_cuts.load();
}

// For FF7RebirthRayTracing, read each present: whether the latest DLSS evaluation had the game's history reset, the
// cut's run still going (the game draws the view the cut ends in the run's frames: the pause menu's stage in both of
// its close's, session 99).
extern "C" __declspec(dllexport) bool FF7NM_InCameraCut() {
  return npcmotion::dlss_probe::g_in_cut.load();
}
// For FF7RebirthRayTracing, read each present: Ray Reconstruction's evaluations so far, through `dlss` the game's DLSS
// evaluations in all (0 while the hook is not in), through `wanted` whether it is on. Its lighting is noise without
// Ray Reconstruction: it stays off while that does not run.
extern "C" __declspec(dllexport) unsigned long long FF7NM_RayReconstructionRuns(unsigned long long* dlss,
                                                                                bool* wanted) {
  if (dlss != nullptr) *dlss = npcmotion::dlss_probe::g_evaluations.load(std::memory_order_relaxed);
  if (wanted != nullptr) *wanted = npcmotion::rr::wanted();
  return npcmotion::dlss_probe::g_rr_evaluations.load(std::memory_order_relaxed);
}
static_assert(std::is_same_v<decltype(&FF7NM_CameraCuts), ff7r::links::CameraCutsFn>);
static_assert(std::is_same_v<decltype(&FF7NM_RayReconstructionRuns), ff7r::links::RayReconstructionRunsFn>);
static_assert(std::is_same_v<decltype(&FF7NM_InCameraCut), ff7r::links::InCameraCutFn>);
