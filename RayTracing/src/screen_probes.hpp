// Stage 5's screen probes (src/screen_probes.hlsl; docs/plan.md, stage 5, "Screen probes, the build"): a probe a
// 16 x 16 pixel tile, traced each frame, the cascades (src/probes.hpp) their world-space cache. Their passes run on the
// probes' root signature, so they are made after probes::Initialize (again after each).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "gi.hpp"

namespace ff7rt::screen_probes {

// Every pass and the buffer, on probes::RootSignature(); the temporal filter's histories for a view rect of at most
// max_width x max_height (at most 3840 x 2160).
bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error);
void Shutdown();

struct Settings {
  uint32_t hits = 1;          // the bounces traced before the cascades take the rest (1 or 2)
  float plane_share = 0.02f;  // a point's tolerance off a probe's plane: this share of its distance (+ 2 cm)
  // The probes' harmonics averaged with their 3 x 3 neighbours' that they see (stage A found it spread a lit room's
  // light into the next behind the same facade, their back walls one plane; stage B added a ray between the two).
  bool filter = true;
  bool adaptive = true;       // adaptive probes where the uniform ones take a cell's point with no weight
  bool temporal = true;       // stage B: each pixel's light blended with its last frames' (off: this frame's alone)
  bool fixed_placing = false, fixed_rays = false;  // tests only: the placing or the rays the same every frame
  uint32_t rays = 64;                              // a probe's rays a frame: 64 or 32 (the cost's)
  bool fresh = false;  // this frame's light without the history (the add-on: the first frame after a frame without)
  uint32_t outlier_cap = 0;  // tests: the temporal filter's cap on an outlier, 3 (0), 4 (1), 6 (2) spreads, none (3)
  bool filter_adaptive = true;  // tests: the adaptive probes filtered with their neighbouring cells' too
  // Tests: -1 the rays' pass as built; 0-15 its TRACE_PARTS variant skipping, at each hit, the cascades' lookup (1),
  // the lamps (2), the sun's shadow ray (4), the albedo's read (8): what each costs.
  int trace_skip = -1;
  // Tests, with trace_skip at least 0: the cascades' lookup at a ray's hit without its visibility test (1: cheaper, but
  // light through walls), with the fade between two cascades as before 2026-11-23 (2), or both (3).
  uint32_t hit_lookup = 0;
  // Tests (stage 6, rough reflections; the tests' form): the light toward the reflection lobe's dominant direction.
  bool along_reflection = false;
};

// One frame's probes and their light at the pixels (in.frame picks the placing and the rays' jitter): into B through
// in.b (the game form), or with `out` added into it, in.out_pitch pixels a row (the tests' form). After the probes'
// update (their constants and lamps the last update's). Once a frame: the temporal filter keeps this frame's view.
// `stamps` (tests): a timestamp before the first pass and after each (kPasses + 1, from index 0).
constexpr uint32_t kPasses = 8;  // Place, Adapt 8, Adapt 4, Trace, Harmonics, Filter, Integrate, Remember
void Record(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings,
            D3D12_GPU_VIRTUAL_ADDRESS out = 0, ID3D12QueryHeap* stamps = nullptr);

// The buffer (the tests read the records).
ID3D12Resource* Buffer();
// Where screen_probes.hlsl keeps its 8 x 8 and 4 x 4 cell maps (a word a cell, a row of (width + cell - 1) / cell
// cells: the cell's adaptive probe or 0xFFFFFFFF), the last frame's view (its word 24: the parity of the history
// written last), and the two histories (16 bytes a pixel of the view rect each: the light as halves, the frames, the
// distance in metres, the spread, the normal). The tests read them.
struct Layout {
  uint64_t map8_at, map4_at, prev_at, history_at;
};
Layout BufferLayout();
constexpr uint32_t kTile = 16, kMaxProbes = 240 * 135, kRecordBytes = 32;

}  // namespace ff7rt::screen_probes
