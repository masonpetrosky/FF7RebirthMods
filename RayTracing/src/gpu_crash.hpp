// GPU crash reports (docs/plan.md, build 3 (8), after session 27's fault): Direct3D 12's DRED (device removed extended
// data) turned on before the game makes its device, and read when the device is removed: the removal reason, the page
// fault's address with the allocations at it, and every command list not finished with its last finished operation
// and the markers before it. Our passes leave markers in the game's lists (Mark), so a report tells ours apart.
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
// system's d3d12.dll; the settings are the process's). Also turns our markers on.
bool Enable(std::string* error);

// Whether our passes leave markers (Enable turned them on).
inline std::atomic<bool> g_markers_on{false};
inline bool MarkersOn() {
  return g_markers_on.load(std::memory_order_relaxed);
}

// Our markers in the game's lists, when markers are on. DRED keeps every operation of a list as a breadcrumb but, on
// this PC's driver, no marker's text (tests/gpu_crash_test.cpp, 2026-11-20): a marker is an event holding that many
// SetMarker operations (its text in each, for PIX or RenderDoc), which the report reads back. The game's lists have
// no such events.
enum class Marker : uint8_t {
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
  kCloseCheck = 22,       // the check's sample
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
};
// Header-only, for the capture manager's sources too (the tests link them without gpu_crash.cpp).
// A marker is one event holding that many SetMarker operations (BeginEvent, the markers, EndEvent), so that two of
// ours with nothing between them stay two (session 109: runs alone merged, a close's marker and its first step's
// read as another step's).
inline void Mark(ID3D12GraphicsCommandList* list, Marker marker) {
  if (!MarkersOn() || list == nullptr) return;
  static const wchar_t kText[] = L"FF7RT";
  list->BeginEvent(0, kText, sizeof(kText));
  for (uint32_t i = 0; i < static_cast<uint32_t>(marker); ++i) list->SetMarker(0, kText, sizeof(kText));
  list->EndEvent();
}
const char* MarkerName(uint32_t run);  // "" when no marker is that many SetMarker operations

// A trail of what our work recorded lately, kept only while markers are on and written into the report, oldest first:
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
  if (!MarkersOn()) return;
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
