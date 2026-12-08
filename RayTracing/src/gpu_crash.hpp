// GPU crash reports (docs/plan.md, build 3 (8), after session 27's fault): Direct3D 12's DRED (device removed extended
// data) turned on before the game makes its device, and read when the device is removed: the removal reason, the page
// fault's address with the allocations at it, and every command list not finished with its last finished operation
// and the markers before it. Our passes leave markers in the game's lists (Mark), so a report tells ours apart.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>
#include <windows.h>

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace ff7rt::gpu_crash {

// Turns DRED's breadcrumbs, their contexts (markers) and page fault reports on for the devices made from now on (the
// system's d3d12.dll; the settings are the process's). Also turns our markers on.
bool Enable(std::string* error);

// Whether our passes leave markers (Enable turned them on).
bool MarkersOn();

// Our markers in the game's lists, when markers are on. DRED keeps every operation of a list as a breadcrumb but, on
// this PC's driver, no marker's text (tests/gpu_crash_test.cpp, 2026-11-20): a marker is that many SetMarker
// operations in a row (its text in each, for PIX or RenderDoc), which the report reads back. The game's lists have no
// such runs.
enum class Marker : uint8_t {
  kSurvey = 2,       // our survey at a culling chain
  kBackToGame = 3,   // the game's operations again
  kSceneAtLight = 4, // the batch and the scene at a light draw (the sun's, the AO's)
  kSunPass = 5,      // our sun pass
  kClose = 6,        // our work at a list's close (surveys, decodes, cuts, BLAS builds, the check, readbacks)
  kTest = 7,         // tests/gpu_crash_test.cpp
  kAoPass = 8,       // our AO pass
  kAmbientPass = 9,        // our ambient light's pass at SampleGI's dispatch (stage 5)
  kSceneFit = 10,          // whether our scene fits the view (scene_fit.hpp), before our passes light it
  kLocalPass = 11,         // our local-light shadow pass
  kDirectLightPass = 12,   // our path-traced direct light pass (DirectLightPT + emissive splat)
  kPathIndirectPass = 13,  // our path-traced indirect pass (Software-SER PathIndirect)
  kReflectionsPass = 14,   // our reflections pass (rays + resolve)
  kWaterPass = 15,         // our 3-pass RT water reflection draw
};
void Mark(ID3D12GraphicsCommandList* list, Marker marker);
const char* MarkerName(uint32_t run);  // "" when no marker is that many SetMarker operations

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
