// GPU crash reports (docs/plan.md, build 3 (8), after session 27's fault): what the GPU was in when the game lost it.
// Our passes leave markers in the game's lists (Mark), so a report tells ours apart. Two forms:
// - Our markers alone, written by the GPU itself into memory of ours that outlives the device (CrumbRing): which of our
//   steps it was in, or that it was in none. The game's own work costs nothing for it.
// - Direct3D 12's DRED (device removed extended data), turned on before the game makes its device: the very operation
//   that it stopped at, the game's too, and the page fault's address with the allocations at it. A breadcrumb after
//   every draw, dispatch, copy and barrier costs 0.35 ms of the GPU's time a frame in Kalm with our lighting off (of
//   6.8; 2026-12-26). Our work also keeps a trail then (Trail) and takes smaller steps. (DRED can keep to markers, but
//   it marks every list of the game's even so: 0.1 ms of the GPU's time there and as much of the RHI thread's.)
// SPDX-License-Identifier: MIT

#pragma once

#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace ff7rt::gpu_crash {

// Turns DRED's breadcrumbs, their contexts (markers) and page fault reports on for the devices made from now on (the
// system's d3d12.dll; the settings are the process's), and with them our markers as events.
bool EnableDred(std::string* error);
// Each device writes to its own markers. Repeated requests for one device reuse its storage.
bool EnableMarkers(ID3D12Device* device, std::string* error);

// Whether DRED reads our markers (EnableDred): only then does our work keep its trail and take smaller steps.
inline std::atomic<bool> g_dred_on{false};
inline bool DredOn() {
  return g_dred_on.load(std::memory_order_relaxed);
}

// Our markers in the game's lists. For DRED, which keeps every operation of a list as a breadcrumb but, on this PC's
// driver, no marker's text (tests/gpu_crash_test.cpp, 2026-11-20): a marker is an event holding that many SetMarker
// operations (its text in each, for PIX or RenderDoc), which the report reads back. The game's lists have no such
// events.
enum class Marker : uint8_t {
  kBegins = 1,             // (no step: the list begins anew, CrumbRing::Begin)
  kSurvey = 2,             // our survey at a culling chain
  kBackToGame = 3,         // the game's operations again
  kSceneAtLight = 4,       // the batch and the scene at a light draw (the sun's, the AO's)
  kSunPass = 5,            // our sun pass
  kClose = 6,              // our work at a list's close (surveys, decodes, cuts, BLAS builds, the check, readbacks)
  kTest = 7,               // tests/gpu_crash_test.cpp
  kAoPass = 8,             // our AO pass
  kAmbientPass = 9,        // our ambient light's pass at SampleGI's dispatch (stage 5)
  kSceneFit = 10,          // whether our scene fits the view (scene_fit.hpp), before our passes light it
  kLocalPass = 11,         // our local-light shadow pass
  kDirectLightPass = 12,   // our path-traced direct light pass (DirectLightPT + emissive splat)
  kPathIndirectPass = 13,  // our path-traced indirect pass (Software-SER PathIndirect)
  kReflectionsPass = 14,   // our reflections pass (rays + resolve)
  kWaterPass = 15,         // our 3-pass RT water reflection draw
  // The capture manager's steps inside its work at a list's close and at a light draw (session 109: a GPU hang in a
  // Dispatch 48 operations into a close's work, which the close's one marker could not tell from its other steps).
  kCloseSurveys = 16,     // the base pass surveys, with their size and decode requests
  kCloseCaptures = 17,    // the mask and albedo captures, the records
  kCloseCuts = 18,        // the cuts
  kCloseBlas = 19,        // the environment's BLAS builds
  kCloseStage = 20,       // the characters' and props' staging
  kCloseDraws = 21,       // the list's characters and props processed in itself
  kCloseCheck = 22,       // the depth check's sample or trace
  kCloseReadbacks = 23,   // the readbacks
  kLightOwnStage = 24,    // at a light draw: the list's own draws staged
  kLightBatch = 25,       // at a light draw: the kept draws' batch
  kLightScene = 26,       // at a light draw: the scene (its instances and TLAS)
  kDrawsSkin = 27,        // a batch or a list's own draws: the positions (skinning, placing)
  kDrawsBlas = 28,        // ... their BLAS builds and refits
  kDrawsInstances = 29,   // ... their instances
  kReplay = 30,           // the kept mesh pass surveys before a compute dispatch of the game's (Manager::ReplayKept)
  kSubsurfaceGuide = 31,  // Ray Reconstruction's subsurface guide after the game's recombine draw (sss_guide.hpp)
  kLevelShadow = 32,      // our copy of the game's shadow map of the whole level, at its pass with it (sun_map.hpp)
  kEnds = 33,             // the GPU finished our last step in this list
  kDiscarded = 34,        // CPU only: this recording will never be submitted
  kCheckScene = 35,       // the depth check builds a scene of its own
  kBlurGuide = 36,        // the colour before the game's blurs kept for Ray Reconstruction (blur_guide.hpp)
  kMotionBlur = 37,       // what the game's motion blur reads kept, to be drawn after it (motion_blur.hpp)
};

// The markers that the GPU writes itself: each has a number of its own, written to the marker's slot once all that its
// list holds before the marker is done. Where the number is there, the GPU got as far. The first of a list's that is
// not there names, with the one before it, the step it was in.
class CrumbRing {
 public:
  static constexpr uint32_t kSlots = 16384;  // of four bytes: a heap's least size. Ours takes some 100 a frame.

  // `slots`: kSlots of them, in memory that the GPU has at `address` (once, before the first marker).
  void Start(const volatile uint32_t* slots, D3D12_GPU_VIRTUAL_ADDRESS address) {
    slots_ = slots;
    address_.store(address, std::memory_order_release);
  }
  bool on() const { return address_.load(std::memory_order_acquire) != 0; }

  // A list begins anew: what it reached in a recording before says nothing about this one.
  void Begin(ID3D12GraphicsCommandList* list) {
    if (on()) Take(list, Marker::kBegins);
  }

  // Keep earlier submissions of this list, even if the GPU has not finished them yet.
  void Discard(ID3D12GraphicsCommandList* list) {
    if (on()) Take(list, Marker::kDiscarded);
  }

  void Leave(ID3D12GraphicsCommandList* list, Marker marker) {
    ID3D12GraphicsCommandList2* writer = nullptr;
    if (!on() || FAILED(list->QueryInterface(IID_PPV_ARGS(&writer)))) return;
    const uint32_t number = Take(list, marker);
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER write = {
        address_.load(std::memory_order_relaxed) + uint64_t{4} * (number % kSlots), number};
    const D3D12_WRITEBUFFERIMMEDIATE_MODE when = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
    writer->WriteBufferImmediate(1, &write, &when);
    writer->Release();
  }

  uint32_t last() const { return last_.load(std::memory_order_relaxed); }  // the number given last, 0: none yet
  struct Crumb {
    uint64_t list = 0;
    Marker marker = Marker::kBegins;
    bool reached = false;
  };
  Crumb At(uint32_t number) const {  // one of the last kSlots numbers
    const uint64_t what = what_[number % kSlots].load(std::memory_order_relaxed);
    return {what >> 8, static_cast<Marker>(what & 0xFF), slots_ != nullptr && slots_[number % kSlots] == number};
  }

 private:
  uint32_t Take(ID3D12GraphicsCommandList* list, Marker marker) {
    const uint32_t number = last_.fetch_add(1, std::memory_order_relaxed) + 1;
    what_[number % kSlots].store(reinterpret_cast<uint64_t>(list) << 8 | static_cast<uint64_t>(marker),
                                 std::memory_order_relaxed);
    return number;
  }

  const volatile uint32_t* slots_ = nullptr;
  std::atomic<D3D12_GPU_VIRTUAL_ADDRESS> address_{0};
  std::atomic<uint32_t> last_{0};
  std::atomic<uint64_t> what_[kSlots] = {};  // the list's address, and its marker in the lowest eight bits
};

// A GPU virtual address is local to its device. The list of devices is published only at startup and never torn
// down, for the same reason as the marker buffers. Device identity is the canonical IUnknown, held for that lifetime.
struct DeviceMarkers {
  IUnknown* identity;
  DeviceMarkers* next;
  CrumbRing ring;
};
inline std::atomic<DeviceMarkers*> g_devices{nullptr};

inline CrumbRing* MarkersOf(IUnknown* identity) {
  for (auto* entry = g_devices.load(std::memory_order_acquire); entry != nullptr; entry = entry->next)
    if (entry->identity == identity) return &entry->ring;
  return nullptr;
}

inline CrumbRing& TheCrumbs(ID3D12GraphicsCommandList* list) {
  static CrumbRing off;
  if (g_devices.load(std::memory_order_acquire) == nullptr || list == nullptr) return off;
  IUnknown* identity = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&identity)))) return off;
  CrumbRing* ring = MarkersOf(identity);
  identity->Release();
  return ring != nullptr ? *ring : off;
}

// Header-only, for the capture manager's sources too (the tests link them without gpu_crash.cpp).
// As an event a marker is that many SetMarker operations (BeginEvent, the markers, EndEvent), so that two of ours with
// nothing between them stay two (session 109: runs alone merged, a close's marker and its first step's read as another
// step's).
inline void Mark(ID3D12GraphicsCommandList* list, Marker marker) {
  if (list == nullptr) return;
  if (CrumbRing& crumbs = TheCrumbs(list); crumbs.on()) return crumbs.Leave(list, marker);
  if (!DredOn()) return;
  static const wchar_t kText[] = L"FF7RT";
  list->BeginEvent(0, kText, sizeof(kText));
  for (uint32_t i = 0; i < static_cast<uint32_t>(marker); ++i) list->SetMarker(0, kText, sizeof(kText));
  list->EndEvent();
}

// Only for lists we own. A recording that never reaches the queue must not look like a GPU stop.
inline void CloseUnused(ID3D12GraphicsCommandList* list) {
  TheCrumbs(list).Discard(list);
  list->Close();
}
inline bool CloseForSubmit(ID3D12GraphicsCommandList* list) {
  Mark(list, Marker::kEnds);
  if (SUCCEEDED(list->Close())) return true;
  TheCrumbs(list).Discard(list);
  return false;
}

const char* MarkerName(uint32_t run);  // "" when no marker is that many SetMarker operations

// A trail of what our work recorded lately, kept only for DRED's report and written into it, oldest first:
// the facts a breadcrumb cannot hold (session 109: which of the game's passes a survey at a list's close replays, with
// which of its tables and which requests). Header-only, as Mark.
inline constexpr size_t kTrailLines = 1024;
struct TrailRing {
  std::mutex mutex;
  std::string lines[kTrailLines];
  size_t next = 0;
};
inline TrailRing& TheTrail() {
  static TrailRing ring;
  return ring;
}
inline void Trail(std::string line) {
  if (!DredOn()) return;
  TrailRing& ring = TheTrail();
  const std::lock_guard lock(ring.mutex);
  ring.lines[ring.next++ % kTrailLines] = std::move(line);
}

// What the report can say about an address: whose it is (a buffer of ours, its offset, the range's owner); empty when
// it is not ours.
using Describe = std::function<std::string(D3D12_GPU_VIRTUAL_ADDRESS)>;

// The report of a removed device (or "not removed").
std::string Report(ID3D12Device* device, const Describe& describe);

// Waits on its own thread for the device's removal (the runtime signals a fence of ours with UINT64_MAX then) and
// hands the report to `write`, once.
class Watcher {
 public:
  ~Watcher() { Stop(); }
  bool Start(ID3D12Device* device, Describe describe, std::function<void(const std::string&)> write,
             std::string* error);
  void Stop();

 private:
  ID3D12Fence* fence_ = nullptr;
  HANDLE removed_ = nullptr, stop_ = nullptr;
  std::thread thread_;
};

}  // namespace ff7rt::gpu_crash
