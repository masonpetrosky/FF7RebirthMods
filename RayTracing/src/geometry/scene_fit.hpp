// Does our scene fit the view? (scene_fit.hlsl; docs/plan.md, stage 5, "Build 2 of the probes"; session 38: in the
// pause menu our scene, the ship, stood in front of the menu's stage, and our sun shadows, AO and ambient light there
// were the ship's.) A compute pass of rays from the camera to a grid of the view's scene depth, judged on the GPU into
// a small buffer of ours. Our passes bind it (a root UAV) and read its first word: 0, our scene fits and they light the
// frame; else they leave it to the game's (the sun's and the AO's pixel shaders discard, the probes and the sky's
// calibration return). Judged before our passes in each command list that lights a view, so it never lags the frame.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "indirect/ray_lift.h"

namespace ff7rt::scene_fit {

constexpr uint32_t kGridX = 64, kGridY = 36;  // the points judged (scene_fit.hlsl)
// Session 109: per row two floats from kMetAt on, where on its ray the row's named instance was met and the game's
// distance there, in cm.
constexpr uint32_t kMetAt = 64;
constexpr uint32_t kWords = kMetAt + 2 * kGridY;  // the verdict buffer's (scene_fit.hlsl says what each holds)
constexpr uint32_t kSerialAt = 14, kFrameAt = 15, kNamesAt = 16;  // build 61: the run's scene, frame, named instances
constexpr uint32_t kPrevVerdictAt = kNamesAt + kGridY;            // previous frame's Fit[0] (used by AtLightingDraw)
constexpr uint32_t kNoName = 0xFFFFFFFFu;
// Session 109: the judgement's points seen past what the game does not show (scene_rays.hlsli, TraceSceneAsSeen: a
// face its rasterizer culls, a character or prop it hides around its camera), the run's sum of them, and the
// judgements with more than its nearer limit of them (the camera inside a mesh).
constexpr uint32_t kThroughAt = kPrevVerdictAt + 1, kThroughSumAt = kThroughAt + 1, kInsideAt = kThroughSumAt + 1;
static_assert(kInsideAt < FF7RT_RAY_LIFTS_SEEN && FF7RT_RAY_LIFTS_SEEN < kMetAt && FF7RT_RAY_LIFTS_SUM < kMetAt,
              "a name a row of the grid, the previous verdict, the culled faces' counts and the ray lifts'");
static_assert(kWords <= FF7RT_RAY_LIFTS_HEAD && FF7RT_RAY_LIFTS_HEAD < FF7RT_BODY_MARKS_AT,
              "the body marks begin behind the verdict's words and the lifts' one");
// The buffer whole, with what RecordMarks leaves of a view of `width` x `height`: the body marks, a bit a pixel, the
// ray lifts, a byte, twice, and the bright marks, a bit (ray_lift.h). Ours holds the marks of 8K, and the lifts too of
// a view up to 4K (the picture before DLSS).
constexpr uint64_t MarksBytes(uint32_t width, uint32_t height) {
  return (FF7RT_BODY_MARKS_AT + uint64_t{FF7RT_BODY_MARKS_ROW(width)} * height) * 4;
}
constexpr uint64_t BufferBytes(uint32_t width, uint32_t height) {
  return MarksBytes(width, height) +
         (2 * uint64_t{FF7RT_RAY_LIFTS_ROW(width)} + FF7RT_BODY_MARKS_ROW(width)) * height * 4;
}
constexpr uint32_t kMostWidth = 7680, kMostHeight = 4320;
constexpr uint64_t kOurBytes = BufferBytes(3840, 2160);
static_assert(kOurBytes >= MarksBytes(kMostWidth, kMostHeight));

// What the pass reads.
struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {};  // the scene depth's depth plane: a descriptor in the bound heap
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;      // the game's View of the frame
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;  // the view's scene (alpha.hlsli)
  D3D12_GPU_VIRTUAL_ADDRESS leaf_positions = 0;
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
// Live recordings supply their list state until submission or discard. Offline
// callers without an owner sample the rolling diagnostic window directly.
bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, const void* owner = nullptr);
void EndRecording(const void* owner, bool submitted);

// What the passes that light the view after it ask of its pixels, into the same buffer: which of them are a character's
// strands though the game does not shade them as hair (body_marks.hlsl), and how far over their surface their rays
// start, where our copy of it stands before the drawn one (ray_lift.hlsl; not without G-buffer A, nor for a view larger
// than we hold). The buffer is in UNORDERED_ACCESS or COMMON and is left in UNORDERED_ACCESS, its writes done. Nothing
// recorded without a TLAS, nor for a view past the most we hold.
struct MarkInputs {
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {}, gbuffer_b = {};                   // descriptors in the bound heap
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;                                       // the game's View of the frame
  uint32_t width = 0, height = 0;                                           // its rect
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;  // the view's scene (alpha.hlsli)
  uint32_t alpha_limits[3] = {};
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_a = {};  // for the lifts
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_c = {};  // for the bright marks, which go with the lifts; none without it
  uint32_t frame = 0;                          // the View's: other pixels ask first in each (asks_first.hlsli)
};
void RecordMarks(ID3D12GraphicsCommandList* list, const MarkInputs& in);

// The verdict as a D3D12 predicate (docs/plan.md, "The game's passes ours replace, as the default"): each judgement
// copies its verdict into a buffer of 8 bytes (0: fits). Between BeginPredicate and EndPredicate (never in a render
// pass: they place barriers) commands run only where the last judgement before them on the GPU found our scene not to
// fit the view (kWhereNotFits: a pass of the game's that ours replace) or only where it found it to fit (kWhereFits:
// what stands in for that pass); Predicate switches between the two. The buffer rests in COMMON outside them, so a list
// may use it whatever ran before it.
enum class Run { kWhereNotFits, kWhereFits };
// One upload word per reserved view, owned through submission by the capture manager.
// The game draws by default. Only a recorded replacement may commit before submission.
constexpr uint32_t kDirectViews = 16;
bool PrepareDirect(ID3D12GraphicsCommandList* list, uint32_t bank);
void CommitDirect(uint32_t bank);
void BeginDirectDraw(ID3D12GraphicsCommandList* list);
void EndDirectDraw(ID3D12GraphicsCommandList* list);

void BeginPredicate(ID3D12GraphicsCommandList* list, Run run);
void Predicate(ID3D12GraphicsCommandList* list, Run run);
void EndPredicate(ID3D12GraphicsCommandList* list);
// Same predicate for the verdict that held BEFORE the latest Record() (what AtLightingDraw predicated on in PT mode).
void BeginPrevPredicate(ID3D12GraphicsCommandList* list, Run run);
void EndPrevPredicate(ID3D12GraphicsCommandList* list);

// For the log: the buffer as one of the last judgements left it (kWords words; scene_fit.hlsl). False before any.
struct Counts {
  uint32_t verdict = 0, points = 0, within = 0, nearer = 0, farther = 0, no_hit = 0, fitted = 0, unfitted = 0;
  uint32_t through = 0;  // of the points, those seen past what the game does not show (scene_fit.hlsl)
  uint32_t inside = 0;   // the judgements so far with more than the nearer limit of their points so
  uint32_t lifted = 0;   // the pixels of the view before whose rays started over our copy of their surface
};
bool Read(Counts* out);

// Build 61: the newest judgement done on the GPU (the readback ring's oldest slot) with what it named: per row of the
// grid an environment instance our rays met nearer than the game's depth (kNoName: none), the serial of the scene it
// traced and the frame it was judged in. `record` numbers the judgements: the same one read again has the same.
// `met`: per row, where on its ray that instance was met and the game's distance there (cm).
struct Named {
  uint64_t record = 0;
  uint32_t verdict = 0, serial = 0, frame = 0;
  uint32_t names[kGridY] = {};
  float met[2 * kGridY] = {};
};
bool ReadNamed(Named* out);
// Drain live feedback once, in recording order, without blocking the GPU.
bool TakeNamed(Named* out);

}  // namespace ff7rt::scene_fit
