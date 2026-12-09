// Does our scene fit the view? (scene_fit.hlsl; docs/plan.md, stage 5, "Build 2 of the probes"; session 38: in the
// pause menu our scene, the ship, stood in front of the menu's stage, and our sun shadows, AO and ambient light there
// were the ship's.) A compute pass of rays from the camera to a grid of the view's scene depth, judged on the GPU into a
// small buffer of ours. Our passes bind it (a root UAV) and read its first word: 0, our scene fits and they light the
// frame; else they leave it to the game's (the sun's and the AO's pixel shaders discard, the probes and the sky's
// calibration return). Judged before our passes in each command list that lights a view, so it never lags the frame.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::scene_fit {

constexpr uint32_t kGridX = 64, kGridY = 36;  // the points judged (scene_fit.hlsl)
constexpr uint32_t kWords = 64;               // the verdict buffer's (scene_fit.hlsl says what each holds)
constexpr uint32_t kSerialAt = 14, kFrameAt = 15, kNamesAt = 16;  // build 61: the run's scene, frame, named instances
constexpr uint32_t kPrevVerdictAt = kNamesAt + kGridY;            // previous frame's Fit[0] (used by AtLightingDraw)
constexpr uint32_t kNoName = 0xFFFFFFFFu;
static_assert(kPrevVerdictAt < kWords, "a name a row of the grid plus previous verdict");

// What the pass reads.
struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {};  // the scene depth's depth plane: a descriptor in the bound heap
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;      // the game's View of the frame
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;  // the view's scene (alpha.hlsli)
  uint32_t alpha_limits[3] = {};
  // Build 61: the scene's environment instances (they come first in its TLAS), its serial and the capture manager's
  // frame (Manager::SceneView's), written back with the instances named.
  uint32_t environment_instances = 0, scene_serial = 0, frame = 0;
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// The verdict buffer (our passes' root UAV), zeroed when made: our scene fits until a judgement says otherwise.
D3D12_GPU_VIRTUAL_ADDRESS Address();
ID3D12Resource* Buffer();

// Judges the view into the buffer: the pass, a barrier, a copy of its counts into the log's readback ring and of its
// verdict into the predicate (below). The buffer starts the list in COMMON (buffers decay to it) and is left in
// UNORDERED_ACCESS, where our passes read it.
void Record(ID3D12GraphicsCommandList* list, const Inputs& in);

// The verdict as a D3D12 predicate (docs/plan.md, "The game's passes ours replace, as the default"): each judgement
// copies its verdict into a buffer of 8 bytes (0: fits). Between BeginPredicate and EndPredicate (never in a render
// pass: they place barriers) commands run only where the last judgement before them on the GPU found our scene not to
// fit the view (kWhereNotFits: a pass of the game's that ours replace) or only where it found it to fit (kWhereFits:
// what stands in for that pass); Predicate switches between the two. The buffer rests in COMMON outside them, so a list
// may use it whatever ran before it.
enum class Run { kWhereNotFits, kWhereFits };
void BeginPredicate(ID3D12GraphicsCommandList* list, Run run);
void Predicate(ID3D12GraphicsCommandList* list, Run run);
void EndPredicate(ID3D12GraphicsCommandList* list);
// Same predicate for the verdict that held BEFORE the latest Record() (what AtLightingDraw predicated on in PT mode).
void BeginPrevPredicate(ID3D12GraphicsCommandList* list, Run run);
void EndPrevPredicate(ID3D12GraphicsCommandList* list);

// For the log: the buffer as one of the last judgements left it (kWords words; scene_fit.hlsl). False before any.
struct Counts {
  uint32_t verdict = 0, points = 0, within = 0, nearer = 0, farther = 0, no_hit = 0, fitted = 0, unfitted = 0;
};
bool Read(Counts* out);

// Build 61: the newest judgement done on the GPU (the readback ring's oldest slot) with what it named: per row of the
// grid an environment instance our rays met nearer than the game's depth (kNoName: none), the serial of the scene it
// traced and the frame it was judged in. `record` numbers the judgements: the same one read again has the same.
struct Named {
  uint64_t record = 0;
  uint32_t verdict = 0, serial = 0, frame = 0;
  uint32_t names[kGridY] = {};
};
bool ReadNamed(Named* out);

}  // namespace ff7rt::scene_fit
