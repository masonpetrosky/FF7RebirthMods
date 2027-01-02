// Offline check of the fit judgement seeing as the game shows (src/geometry/scene_fit.hlsl;
// src/lighting/scene_rays.hlsli, TraceSceneAsSeen). Session 109: a slow camera turn on the ship's deck swung the camera
// into a parasol's canopy; the game stops showing the parasol around its camera (it goes on drawing it), our camera
// rays met the canopy on 93% of the view, and the frame was judged not to fit: the game's light for as long as the
// camera stood there. The judgement now looks past what the game does not show nearer than its depth: the characters
// and props (it hides them around its camera) and the one-sided faces met from behind (its rasterizer culls them); a
// face of the environment met from the front stays in the way (scenery of another place). Later in session 109: a run
// through the ship's hall brushed a palm's fronds past the camera; for one frame 1,722 of 2,238 points met a frond 4-10
// cm away, nearer than the game's near plane (10 cm), which its rasterizer clips, and the frame was judged not to fit:
// the game's light flashed in for a frame, twice within 80 ms. And from 0.3-2 m every point our scene was nearer at met
// a cut-out surface, where the game's own cut-out is open. The judgement now starts at the game's near plane and looks
// past cut-out surfaces nearer than the game's depth. A scene made here, no capture: the camera at the origin looking
// along +x (90 degrees wide), a wall across the view 5 m away, which is what the depth shows; then around the camera a
// box of 1 m, wound outward (its inside all back faces, as a mesh's shell seen from inside) or inward (its inside
// fronts), as an instance of the environment or as a prop; and sheets across the view with their backs to the camera.
// Every instance carries the flag and the mask the add-on gives its own
// (D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE; draws.hpp's mask bits). fit_seen_test [--gbv]
//   - the wall alone fits; against a depth twice as far it is nearer at every point and counted so (an environment's
//     front face is never passed), and fits again with its own depth;
//   - the camera inside an outward box: still fits, every point within 1% and seen past it, the judgement counted as
//     one with the camera inside a mesh; an environment's box is named by every row (stale scenery standing around
//     the camera with its back to it must still be found), a prop's by none;
//   - the camera inside an inward box: a prop's is looked past like the parasol (fits, nothing named); the
//     environment's is nearer at every point, named, and the frame does not fit;
//   - where the depth shows the box itself (the game draws it there): within at every point, nothing passed, for the
//     environment's outward box (a two-sided material seen from behind) and for a prop's inward one;
//   - a prop nearer than a depth our scene holds nothing at: no hit at any point, does not fit (a prop passed does not
//     make a scene of another place fit);
//   - eight sheets of the environment with their backs to the camera: all passed, fits; nine: the ninth is met
//     (kCulledFaces), nearer;
//   - an opaque front of the environment 5 cm before the camera, nearer than the near plane (10 cm): not met at any
//     point, fits, nothing named; 12 cm before it: nearer at every point, named, does not fit;
//   - a cut-out sheet of the environment 1 m before the camera, its front or its back to it: passed at every point,
//     fits, named by every row; twelve of them: all passed (no limit as the culled faces'); where the depth shows the
//     cut-out sheet itself: within at every point, nothing passed; one whose mask drops it everywhere is not there
//     (nothing passed, nothing named);
//   - an opaque front behind a cut-out sheet, both nearer than the depth: nearer at every point and named (the
//     cut-out passed on the way); a cut-out sheet behind an opaque front: not counted as passed.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <barrier>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "body_marks.hpp"
#include "capture/capture_manager.hpp"
#include "direct_history.hpp"
#include "geometry/draws.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu.hpp"
#include "gpu/accel.hpp"
#include "gpu/view_layout.h"
#include "indirect/probes.hpp"
#include "kPointProposals.h"
#include "kScenerySamples.h"
#include "lamp_draws.hpp"
#include "lamp_scan_checks.hpp"
#include "light_shape.hpp"
#include "player_lighting.hpp"
#include "probe_memory.hpp"
#include "ray_lift.hpp"
#include "shot_lights.hpp"
#include "shown_light.hpp"
#include "shown_sky_checks.hpp"
#include "textures.hpp"

namespace {

using Soup = std::vector<float>;  // three vertices a triangle

// A square of half-size `half` centred at `c` across the axis `axis` (0 x, 1 y, 2 z), its front (with the add-on's
// instance flag) on the side `side` of the axis.
void Square(Soup* soup, const float c[3], int axis, float side, float half) {
  const int u = (axis + 1) % 3, v = (axis + 2) % 3;
  const float su[4] = {-1, 1, 1, -1}, sv[4] = {-1, -1, 1, 1};
  float p[4][3];
  for (int i = 0; i < 4; ++i) {
    p[i][axis] = c[axis];
    p[i][u] = c[u] + su[i] * half;
    p[i][v] = c[v] + sv[i] * half;
  }
  // (p1 - p0) x (p2 - p0) points along +axis; with the flag DXR calls a face a front from the side that points away
  // from (the wall alone against a farther depth checks it).
  static const int toward_minus[6] = {0, 1, 2, 0, 2, 3}, toward_plus[6] = {0, 2, 1, 0, 3, 2};
  const int* order = side > 0 ? toward_plus : toward_minus;
  for (int k = 0; k < 6; ++k) soup->insert(soup->end(), p[order[k]], p[order[k]] + 3);
}

// A strip that stands across y on the plane x = 0, `deep` back along +x and `half` up and down, its front toward -y.
Soup Strip(float deep, float half) {
  const float p[4][3] = {{0, 0, -half}, {deep, 0, -half}, {deep, 0, half}, {0, 0, half}};
  Soup soup;
  for (const int k : {0, 2, 1, 0, 3, 2}) soup.insert(soup.end(), p[k], p[k] + 3);  // (Square's order for fronts)
  return soup;
}

// A box of half-size `half` around the origin, its fronts outside (`outward`) or inside.
Soup Box(float half, bool outward) {
  Soup soup;
  for (int axis = 0; axis < 3; ++axis)
    for (const float side : {-1.0f, 1.0f}) {
      float c[3] = {0, 0, 0};
      c[axis] = side * half;
      Square(&soup, c, axis, outward ? side : -side, half);
    }
  return soup;
}

// A box round the origin, `half` tiles from the middle to a wall, its fronts outside (`outward`) or inside; the wall
// ahead (+x) without the tiles whose corners are in [from, to) across and up: a window. A tile is a little over a
// metre, so that no wall stands on the probes' lattice.
constexpr float kTile = 107;
constexpr int kRoom = 5;  // the room's half size, in tiles
Soup Room(int half, bool outward, int from, int to) {
  Soup soup;
  for (int axis = 0; axis < 3; ++axis)
    for (const int side : {-1, 1})
      for (int u = -half; u < half; ++u)
        for (int v = -half; v < half; ++v) {
          if (axis == 0 && side > 0 && u >= from && u < to && v >= from && v < to) continue;
          float c[3];
          c[axis] = static_cast<float>(side * half) * kTile;
          c[(axis + 1) % 3] = (static_cast<float>(u) + 0.5f) * kTile;
          c[(axis + 2) % 3] = (static_cast<float>(v) + 0.5f) * kTile;
          Square(&soup, c, axis, static_cast<float>(outward ? side : -side), kTile / 2);
        }
  return soup;
}

struct Blas {
  ID3D12Resource* soup = nullptr;
  ID3D12Resource* buffer = nullptr;
};

bool CheckSceneryPairs(ff7rt::test::Gpu& gpu, std::string& error) {
  using namespace ff7rt;
  constexpr UINT step = probes::kPairEvery, side = 4 * step, frames = 256;
  constexpr UINT pairs = side * side / 2;
  struct Pair {
    UINT x, y, u, v, sun, cells;
    float weight, moment;
    float hair, hair_cosine, hair_half;
    float light, light_cosine, light_half, rejected;
  };
  static_assert(sizeof(Pair) == 60);
  double light = 0, light_cosine = 0, light_half = 0, rejected = 0;
  double hair = 0, hair_cosine = 0, hair_half = 0;
  double integral = 0, moment = 0;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(
      gpu.device,
      {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 7)},
      "scenery pairs", &error));
  if (!root) return false;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
  pipeline.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kScenerySamples, sizeof(kScenerySamples), "scenery pairs", &error));
  Microsoft::WRL::ComPtr<ID3D12Resource> data;
  constexpr UINT size = sizeof(Pair) * pairs * frames;
  data.Attach(gpu.Uav(size));
  Microsoft::WRL::ComPtr<ID3D12Resource> maps;
  maps.Attach(gpu.Uav(probes::kHairLightNext * pairs * frames));
  if (!pipeline || !data || !maps) return false;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootUnorderedAccessView(0, data->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(1, maps->GetGPUVirtualAddress());
    list->SetPipelineState(pipeline.Get());
    list->Dispatch((side / 2 + 7) / 8, (side + 7) / 8, frames);
    compute::UavBarrier(list);
  });
  const auto bytes = gpu.Read(data.Get(), size);
  if (bytes.size() != size) return false;

  // Every pixel must occur exactly once. All offsets inside a 3x3 tile used
  // to choose the same partner tile, lending whole patches of shade at once.
  UINT first[side][side] = {}, uniform = 0;
  static_assert(probes::kDefaultSceneryPairs == 0);
  UINT coverage[pairs] = {};
  UINT same[3] = {}, counts[9] = {};
  for (UINT f = 0; f < frames; ++f) {
    bool seen[side][side] = {};
    UINT partners[4][4] = {}, strata[4][4] = {};
    for (UINT i = 0; i < pairs; ++i) {
      Pair p;
      std::memcpy(&p, bytes.data() + (f * pairs + i) * sizeof(p), sizeof(p));
      if (!(p.weight > 0 && p.moment > 0 && p.moment <= p.weight)) {
        error = "invalid daylight direction, fallback or overlapping density";
        return false;
      }
      if (!(p.hair > 0 && p.hair_cosine >= 0 && p.hair_half >= 0)) {
        error = "invalid hair visibility sample";
        return false;
      }
      if (!(p.light > 0 && p.light_cosine >= 0 && p.light_half >= 0 && p.rejected >= 0)) {
        error = "invalid guided hair light sample";
        return false;
      }
      light += p.light;
      light_cosine += p.light_cosine;
      light_half += p.light_half;
      rejected += p.rejected;
      hair += p.hair;
      hair_cosine += p.hair_cosine;
      hair_half += p.hair_half;
      integral += p.weight;
      moment += p.moment;
      // Each of nine strata should occur independently. A shared 3x3
      // pattern suppresses adjacent matches even when every stratum occurs.
      const UINT cell = p.cells & 255;
      if (cell >= 9) return false;
      ++counts[cell];
      for (UINT j = 0; j < 3; ++j) {
        const UINT other = (p.cells >> (8 * (j + 1))) & 255;
        if (other >= 9) return false;
        same[j] += cell == other;
      }
      // Bit 4 * sector + ring. The three masks select a column, a row and a 2 by 2 quadrant.
      coverage[i] |= p.sun;
      for (UINT j = 0; j < 4; ++j) {
        if (!(p.sun & (0x1111u << j)) || !(p.sun & (0xFu << (4 * j))) ||
            !(p.sun & (0x33u << (2 * (j % 2) + 8 * (j / 2))))) {
          error = "four sun rays missed a ring, sector or quadrant";
          return false;
        }
      }
      const UINT a = (p.x >> 16) + 3 * (p.y >> 16), b = (p.u >> 16) + 3 * (p.v >> 16);
      if (a >= 9 || a != b) return false;
      p.x &= 65535u;
      p.y &= 65535u;
      p.u &= 65535u;
      p.v &= 65535u;
      if (p.x >= side || p.y >= side || p.u >= side || p.v >= side || seen[p.y][p.x] || seen[p.v][p.u]) return false;
      if (p.x % step != p.u % step || p.y % step != p.v % step) return false;
      const UINT dx = (p.x / step) ^ (p.u / step), dy = (p.y / step) ^ (p.v / step);
      if (std::max(dx, dy) != 2u) return false;
      seen[p.y][p.x] = seen[p.v][p.u] = true;
      strata[p.y / step][p.x / step] |= 1u << a;
      strata[p.v / step][p.u / step] |= 1u << b;
      ++first[p.y][p.x];
      partners[p.y / step][p.x / step] |= 1u << (dy * 4 + dx);
      partners[p.v / step][p.u / step] |= 1u << (dy * 4 + dx);
    }
    for (const auto& row : strata)
      for (UINT mask : row)
        if (mask != 511u) return false;
    for (const auto& row : partners)
      for (UINT mask : row) uniform += (mask & (mask - 1)) == 0;
  }
  // Under cosine-weighted sampling the mean cosine is 2/3. The proposal mixture
  // must preserve both that and the total incident light even with overlapping caps.
  constexpr double samples = pairs * frames;
  if (std::abs(integral / samples - 1.0) > 0.035 || std::abs(moment / samples - 2.0 / 3) > 0.025) {
    error = "daylight sampling changed diffuse energy or mean cosine";
    return false;
  }
  if (std::abs(hair / samples - 1.0) > 0.01 || std::abs(hair_cosine / samples - 2.0 / 3) > 0.01 ||
      std::abs(hair_half / samples - 0.5) > 0.01) {
    error = "guided visibility changed folded diffuse energy, mean cosine or half-plane lighting";
    return false;
  }
  if (std::abs(light / samples - 1.0) > 0.01 || std::abs(light_cosine / samples - 2.0 / 3) > 0.01 ||
      std::abs(light_half / samples - 0.5) > 0.01 || std::abs(rejected / samples - 0.25) > 0.015) {
    error = "guided hair light changed diffuse energy, mean cosine, half-plane lighting or rejection frequency";
    return false;
  }
  // Expected 2,048 matches each. Allow more than five standard deviations.
  const auto expected = [](UINT n) { return n >= 1800 && n <= 2300; };
  for (UINT n : counts)
    if (!expected(n)) {
      error = "independent scenery strata have uneven coverage";
      return false;
    }
  for (UINT n : same)
    if (!expected(n)) {
      error = "scenery sampling pattern repeats or avoids nearby samples";
      return false;
    }
  for (UINT bins : coverage) {
    if (bins != 0xFFFFu) {
      error = "some parts of the sun were never sampled";
      return false;
    }
  }
  for (const auto& row : first)
    for (UINT n : row)
      if (n < frames / 3 || n > 2 * frames / 3) return false;
  return uniform < frames;
}

bool CheckPointProposals(ff7rt::test::Gpu& gpu, std::string& error) {
  using namespace ff7rt;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRoot(gpu.device, 0, 1, 1, "point proposals", &error));
  if (!root) return false;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
  pipeline.Attach(compute::MakePipeline(gpu.device, root.Get(), kPointProposals, sizeof(kPointProposals),
                                        "point proposals", &error));
  Microsoft::WRL::ComPtr<ID3D12Resource> cells;
  cells.Attach(gpu.Uav(128 + 2050 * 24));
  if (!pipeline || !cells) return false;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootUnorderedAccessView(0, cells->GetGPUVirtualAddress());
    list->SetPipelineState(pipeline.Get());
    for (UINT step = 0; step < 4; ++step) {
      list->SetComputeRoot32BitConstant(1, step, 0);
      list->Dispatch(step == 1 ? 33 : 1, 1, 1);
      compute::UavBarrier(list);
    }
  });
  // Counts, cleared heads, success flags, padding, then four output points.
  const UINT expected[28] = {2051, 2, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1024, 1024, 1024, 1024};
  const auto bytes = gpu.Read(cells.Get(), sizeof(expected));
  return bytes.size() == sizeof(expected) && std::memcmp(bytes.data(), expected, sizeof(expected)) == 0;
}
}  // namespace

int main(int argc, char** argv) {
  bool gbv = false;
  // --part NAME,NAME...: those alone, "fit" the scene's fit itself (tools/run_tests.sh runs the long ones side by
  // side).
  std::string parts;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--gbv") == 0) gbv = true;
    if (std::strcmp(argv[i], "--part") == 0 && i + 1 < argc) parts = "," + std::string(argv[++i]) + ",";
  }
  size_t taken = 0;
  const auto wanted = [&](const char* name) {
    const bool yes = parts.empty() || parts.find("," + std::string(name) + ",") != std::string::npos;
    taken += yes;
    return yes;
  };
  ff7rt::test::Checks check;
  {
    // The same section in the base pass and shadow passes needs one view. Nearby
    // frames with compensating low bits in camera X must never share that view.
    using ff7rt::capture::ViewKey;
    // Gongaga, frames 5598 and 5599. X changed from 0xc63d433d to 0xc63d433c.
    const uint32_t bits[] = {0xc63d433cu, 0xc873cc53u, 0xc567d003u};
    float position[3];
    std::memcpy(position, bits, sizeof(position));
    for (uint32_t frame : {0u, 5599u, 0xFFFFFFFFu}) {
      const uint64_t key = ViewKey(frame, position);
      check(key != 0 && key == ViewKey(frame, position), "identical views need one nonzero key");
      for (uint32_t age = 1; age < 8; ++age) {
        const uint32_t other = frame - age;
        const uint32_t moved = bits[0] ^ ((frame ^ other) & 255u);
        float prior[3] = {0, position[1], position[2]};
        std::memcpy(prior, &moved, sizeof(moved));
        check(key != ViewKey(other, prior), "old pose selected by subpixel camera motion");
        check(key != ViewKey(frame, prior), "different views in one frame shared a key");
        check(key != ViewKey(other, position), "stationary views kept an earlier pose");
      }
    }
  }
  {
    // A ReShade list can be reset between capture and replay. Clear its per-frame work,
    // retain its TLAS recorder, and never share it with a different command list.
    ff7rt::capture::ListWork work;
    int calls = 0;
    work.scene_builder = {&calls, [](void* context, D3D12_GPU_VIRTUAL_ADDRESS, uint32_t, ID3D12Resource*,
                                     D3D12_GPU_VIRTUAL_ADDRESS) { ++*static_cast<int*>(context); }};
    work.draw_count = 1;
    work.Clear();
    if (work.scene_builder.build && work.scene_builder.context == &calls)
      work.scene_builder.build(work.scene_builder.context, 0, 0, nullptr, 0);
    check(calls == 1 && !work.HasWork(), "list reset lost its ReShade scene builder or kept stale work");
    check(!ff7rt::capture::ListWork{}.scene_builder.build, "fresh command list has another list's scene builder");
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::fprintf(stderr, "no Direct3D 12 device\n");
    return 2;
  }
  std::string proposal_error;
  if (!CheckPointProposals(gpu, proposal_error)) {
    std::fprintf(stderr, "bounce point capacity checks failed %s\n", proposal_error.c_str());
    return 1;
  }
  if (!CheckSceneryPairs(gpu, proposal_error)) {
    std::fprintf(stderr, "scenery sampling checks failed %s\n", proposal_error.c_str());
    return 1;
  }
  ID3D12Device5* device5 = nullptr;
  if (FAILED(gpu.device->QueryInterface(IID_PPV_ARGS(&device5)))) {
    std::fprintf(stderr, "no ray tracing device\n");
    return 2;
  }
  std::string error;
  if (!ff7rt::scene_fit::Initialize(gpu.device, &error)) {
    std::fprintf(stderr, "the fit judgement: %s\n", error.c_str());
    return 2;
  }

  // The View: the camera at the origin of the translated world, +x ahead; the projection inverted as the game's rows
  // are read (scene_rays.hlsli, Unproject: a point = the rows' sum over w), reverse Z with the near plane at 10 cm.
  constexpr uint32_t kWidth = 256, kHeight = 144;
  constexpr float kNearPlane = 10, kTanX = 1.0f, kTanY = 0.5625f, kWall = 500;
  std::vector<float> view(1024, 0.0f);
  float* clip_to_world = view.data() + FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD / 4;
  clip_to_world[0 * 4 + 1] = kTanX;              // clip x: to the side
  clip_to_world[1 * 4 + 2] = kTanY;              // clip y: up
  clip_to_world[2 * 4 + 3] = 1.0f / kNearPlane;  // device depth: w
  clip_to_world[3 * 4 + 0] = 1.0f;               // ahead
  float* size = view.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE / 4;
  size[0] = kWidth, size[1] = kHeight, size[2] = 1.0f / kWidth, size[3] = 1.0f / kHeight;
  // The game's own scales of its sun (sun_scale.hlsli): all of it, by one fog region round everything; and none.
  const int one_region = 1;
  memcpy(view.data() + FF7RT_VIEW_FOG_CONTEXTS / 4, &one_region, 4);
  view[FF7RT_VIEW_FOG_REGIONS / 4 + 3] = 1e6f;
  view[FF7RT_VIEW_SUN_MODIFIER / 4] = 1;
  ID3D12Resource* no_sun_buffer = gpu.Upload(view);
  view[FF7RT_VIEW_FOG_LIGHTS / 4] = 1;
  ID3D12Resource* view_buffer = gpu.Upload(view);

  // The depths the game might show: the wall's, one twice as far, the box's far side's (a plane across +x each).
  constexpr float kBox = 50;
  const float depths[3] = {kNearPlane / kWall, kNearPlane / (2 * kWall), kNearPlane / kBox};
  ID3D12Resource* depth_textures[3] = {};
  ID3D12DescriptorHeap* heap = nullptr;
  const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  for (int i = 0; i < 3; ++i) {
    std::vector<uint8_t> bytes(size_t{kWidth} * kHeight * 4);
    for (size_t p = 0; p < size_t{kWidth} * kHeight; ++p) memcpy(bytes.data() + p * 4, &depths[i], 4);
    depth_textures[i] = ff7rt::test::PixelTexture(gpu, bytes, kWidth, kHeight, DXGI_FORMAT_R32_FLOAT);
    if (depth_textures[i] == nullptr || heap == nullptr) {
      std::fprintf(stderr, "no depth texture\n");
      return 2;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T{static_cast<UINT>(i)} * increment;
    gpu.device->CreateShaderResourceView(depth_textures[i], nullptr, h);
  }
  enum Depth { kWallDepth, kFarDepth, kBoxDepth };

  // The meshes, a BLAS each: the wall (its front to the camera), the two boxes, a sheet with its back to the camera.
  Soup wall, sheet, floor;
  const float wall_at[3] = {kWall, 0, 0}, sheet_at[3] = {0, 0, 0};
  Square(&wall, wall_at, 0, -1, 4000);
  Square(&sheet, sheet_at, 0, +1, 4000);
  Square(&floor, sheet_at, 2, +1, 20000);
  // At the centre of the wall sunlight escapes through a seam between a higher and a lower piece of lining.
  // The last two squares can be one section or unrelated edges on opposite sides of a window.
  Soup cabin;
  const float skin[3] = {kWall - 90, 0, 0}, left[3] = {kWall - 18, -18, 0}, right[3] = {kWall + 18, 18, 0};
  Square(&cabin, skin, 0, -1, 4000);
  Square(&cabin, left, 0, +1, 12);
  Square(&cabin, right, 0, +1, 12);
  // The last two are the wall and the sheet again as cut-out surfaces (their geometry not opaque: each candidate
  // goes through the alpha test, alpha.hlsli, which keeps it where its mesh has no record).
  const Soup soups[] = {wall,
                        Box(kBox, true),
                        Box(kBox, false),
                        sheet,
                        Room(kRoom, false, 0, 2),
                        Room(kRoom, false, 0, 1),
                        Room(kRoom, false, 0, 0),
                        Room(kRoom + 2, true, -2, 4),
                        Room(kRoom, false, -kRoom, kRoom),
                        Room(kRoom + 2, true, -kRoom - 2, kRoom + 2),
                        floor,
                        Strip(200, 4000),
                        cabin,
                        cabin,
                        wall,
                        sheet};
  enum Mesh {
    kWallMesh,
    kOutwardBox,
    kInwardBox,
    kSheet,
    kWideRoom,
    kNarrowRoom,
    kThinRoom,
    kRoomOutside,
    kOpenRoom,
    kOpenOutside,
    kFloor,
    kStrip,
    kLining,
    kSeparateEdges,
    kCutWall,
    kCutSheet,
    kMeshes
  };
  static_assert(std::size(soups) == kMeshes);
  Blas blases[kMeshes];
  for (int m = 0; m < kMeshes; ++m) {
    blases[m].soup = gpu.Upload(soups[m]);
    D3D12_RAYTRACING_GEOMETRY_DESC desc[3] = {};
    auto inputs = ff7rt::accel::BlasInput(
        {blases[m].soup->GetGPUVirtualAddress(), static_cast<uint32_t>(soups[m].size() / 9)}, desc,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
        m >= kCutWall ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE);
    if (m == kLining || m == kSeparateEdges) {
      inputs.NumDescs = m == kLining ? 2 : 3;
      desc[0].Triangles.VertexCount = 6;
      for (UINT section = 1; section < inputs.NumDescs; ++section) {
        desc[section] = desc[0];
        desc[section].Triangles.VertexBuffer.StartAddress += section * 18 * sizeof(float);
      }
      if (m == kLining) desc[1].Triangles.VertexCount = 12;
    }
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
    device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    blases[m].buffer = gpu.Accel(info.ResultDataMaxSizeInBytes);
    ID3D12Resource* scratch =
        gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, info.ScratchDataSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ID3D12GraphicsCommandList4* list4 = nullptr;
      list->QueryInterface(IID_PPV_ARGS(&list4));
      D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build = {};
      build.DestAccelerationStructureData = blases[m].buffer->GetGPUVirtualAddress();
      build.Inputs = inputs;
      build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
      list4->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
      list4->Release();
    });
    scratch->Release();
  }

  // A scene: the meshes placed in x, y and z, the environment's first, a TLAS over them.
  struct Placed {
    Mesh mesh;
    float x = 0;
    bool prop = false;
    float y = 0;
    bool skinned = false;
    float z = 0;
    bool one_sided = false;  // drawn from its front alone
  };
  std::vector<ID3D12Resource*> kept;
  const auto scene = [&](const std::vector<Placed>& placed) {
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> descs(placed.size());
    for (size_t i = 0; i < placed.size(); ++i) {
      D3D12_RAYTRACING_INSTANCE_DESC& d = descs[i];
      d = {};
      d.Transform[0][0] = d.Transform[1][1] = d.Transform[2][2] = 1;
      d.Transform[0][3] = placed[i].x;
      d.Transform[1][3] = placed[i].y;
      d.Transform[2][3] = placed[i].z;
      d.InstanceID = static_cast<UINT>(i);
      d.InstanceContributionToHitGroupIndex = placed[i].skinned ? 1u : 0u;
      // group_instances.hlsl's mask for the environment's, draw_geometry.hlsl's for a prop that casts.
      d.InstanceMask = placed[i].prop ? ff7rt::draws::kAllInstances & ~ff7rt::draws::kStatic
                                      : ff7rt::draws::kAllInstances & ~ff7rt::draws::kDynamic;
      if (!placed[i].skinned) d.InstanceMask &= ~ff7rt::draws::kBodies;
      d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE;  // draw_geometry.hlsl, BatchInstances
      if (!placed[i].one_sided) {
        d.Flags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
        d.InstanceMask &= ~ff7rt::draws::kOneSided;
      }
      d.AccelerationStructure = blases[placed[i].mesh].buffer->GetGPUVirtualAddress();
    }
    ID3D12Resource* instances = gpu.Upload(descs);
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs =
        ff7rt::accel::TlasInputs(instances->GetGPUVirtualAddress(), static_cast<uint32_t>(descs.size()));
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
    device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    ID3D12Resource* tlas = gpu.Accel(info.ResultDataMaxSizeInBytes);
    ID3D12Resource* scratch =
        gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, info.ScratchDataSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ID3D12GraphicsCommandList4* list4 = nullptr;
      list->QueryInterface(IID_PPV_ARGS(&list4));
      D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build = {};
      build.DestAccelerationStructureData = tlas->GetGPUVirtualAddress();
      build.Inputs = inputs;
      build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
      list4->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
      list4->Release();
    });
    scratch->Release();
    kept.push_back(instances);
    kept.push_back(tlas);
    return tlas->GetGPUVirtualAddress();
  };

  // A judgement: the same view judged nine times, so that the one read back (the oldest of the log's ring) is the
  // second of them, its verdict settled.
  ID3D12Resource* nothing = gpu.Upload(std::vector<uint32_t>(64, 0u));  // no record, UV or mask is read: all kept
  // Mesh records (alpha.hlsli: two words a mesh, an instance's ID its first) that call instance 1's mask transparent:
  // its candidates are dropped everywhere.
  constexpr uint32_t kRecords = 16;
  std::vector<uint32_t> dropped_words(2 * kRecords, 0u);
  dropped_words[2 * 1 + 1] = 0x40000001u;  // survey.hpp's kMaskTransparent
  ID3D12Resource* instance_1_dropped = gpu.Upload(dropped_words);
  struct Judged {
    ff7rt::scene_fit::Counts counts;
    ff7rt::scene_fit::Named named;
  };
  uint32_t frame = 1;
  const auto judge = [&](D3D12_GPU_VIRTUAL_ADDRESS tlas, Depth depth, uint32_t environment_instances,
                         bool drop_instance_1 = false) {
    for (int run = 0; run < 9; ++run)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &heap);
        ff7rt::scene_fit::Inputs in;
        in.depth = heap->GetGPUDescriptorHandleForHeapStart();
        in.depth.ptr += UINT64{static_cast<UINT>(depth)} * increment;
        in.view = view_buffer->GetGPUVirtualAddress();
        in.tlas = tlas;
        in.records = in.uv_soup = in.masks = nothing->GetGPUVirtualAddress();
        if (drop_instance_1) {
          in.records = instance_1_dropped->GetGPUVirtualAddress();
          in.alpha_limits[0] = kRecords;
        }
        in.environment_instances = environment_instances;
        in.scene_serial = 1;
        in.frame = frame++;
        ff7rt::scene_fit::Record(list, in);
      });
    Judged j;
    check(ff7rt::scene_fit::Read(&j.counts) && ff7rt::scene_fit::ReadNamed(&j.named), "no judgement read back");
    return j;
  };
  constexpr uint32_t kPoints = ff7rt::scene_fit::kGridX * ff7rt::scene_fit::kGridY;
  constexpr uint32_t kRows = ff7rt::scene_fit::kGridY, kNoName = ff7rt::scene_fit::kNoName;
  const auto rows_naming = [](const Judged& j, uint32_t instance) {
    uint32_t rows = 0;
    for (const uint32_t name : j.named.names) rows += name == instance;
    return rows;
  };
  const auto say = [&](const char* what, const Judged& j) {
    std::printf(
        "%s: %s; of %u points within %u, nearer %u, farther %u, no hit %u; seen past what the game does not "
        "show %u; rows naming nothing %u\n",
        what, j.counts.verdict == 0 ? "fits" : "does not fit", j.counts.points, j.counts.within, j.counts.nearer,
        j.counts.farther, j.counts.no_hit, j.counts.through, rows_naming(j, kNoName));
  };
  const auto all = [&](const Judged& j, uint32_t ff7rt::scene_fit::Counts::* member) {
    return j.counts.points == kPoints && j.counts.*member == kPoints;
  };
  using C = ff7rt::scene_fit::Counts;

  // The wall alone.
  const D3D12_GPU_VIRTUAL_ADDRESS alone = scene({{kWallMesh}});
  // Use the same view, depth and BLASes to test the shipped lighting paths without capture files.
  // Move a second sheet 30 cm in front of the shaded wall, then take it away.
  // Translate a 4000 cm half-width sheet sideways so its left edge crosses the wall.
  const auto blocker = [&](float gap, float y = 0) { return scene({{kWallMesh}, {kSheet, kWall - gap, false, y}}); };
  // What belongs to a character or a prop before the wall: its cut-out cards, or a solid sheet.
  using ff7rt::test::kCardGaps;
  const auto card = [&](float gap) { return Placed{kCutSheet, kWall - gap, true, 0, true}; };
  const auto solid = [&](float gap, bool skinned) { return Placed{kSheet, kWall - gap, true, 0, skinned}; };
  // A cabin's skin with its back to the wall, and its lining before that, half on each side of an opening.
  const Placed hull = {kWallMesh, -90, true, 0, false, 0, true};
  const auto lining = [&](float opening, float side) {
    return Placed{kSheet, kWall - 50, true, side * (4000 + opening / 2), false, 0, true};
  };
  const ff7rt::test::LightingScenes lighting = {
      alone,
      blocker(30),
      blocker(90),
      blocker(180),
      blocker(30, 4000 - 125),
      blocker(30, 4000 + 125),
      blocker(180, 4000 - 125),
      scene({{kWallMesh}, card(kCardGaps[0])}),
      scene({{kWallMesh}, card(kCardGaps[0]), card(kCardGaps[1]), card(kCardGaps[2])}),
      scene({{kWallMesh}, card(kCardGaps[0]), solid(kCardGaps[1], false)}),
      scene({{kWallMesh}, solid(30, true)}),
      scene({{kWallMesh}, solid(30, false)}),
      scene({{kWallMesh}, solid(2, true)}),
      scene({{kWallMesh, -ff7rt::test::kLiftStale}}),
      scene({{kWallMesh}, card(5)}),
      scene({{kWallMesh}, card(1)}),
      scene({{kWallMesh}, card(2)}),
      scene({{kWallMesh}, solid(2, true)}),
      scene({{kWallMesh}, solid(90, true)}),
      scene({{kWallMesh}, hull}),
      scene({{kWallMesh}, {kWallMesh, -90, true}}),
      scene({{kWallMesh}, lining(100, 1), lining(100, -1)}),
      scene({{kWallMesh}, lining(100, 1), lining(100, -1), hull}),
      scene({{kWallMesh}, lining(7, 1), lining(7, -1)}),
      scene({{kWallMesh}, lining(7, 1), lining(7, -1), hull}),
      scene({{kWallMesh}, {kLining, 0, true, 0, false, 0, true}}),
      scene({{kWallMesh}, {kSeparateEdges, 0, true, 0, false, 0, true}}),
      scene({{kWallMesh}, {kFloor, 0, false, 0, false, 600}}),
      scene({{kWallMesh}, {kFloor, kWall + 20000, false, 0, false, 600}}),
      scene({{kWallMesh}, {kSheet, kWall - 3000, false, 0, false, 4000}, {kFloor}})};
  if (wanted("shown_sky")) ff7rt::test::CheckShownSky(gpu, check);
  if (wanted("shown_light")) ff7rt::test::CheckShownLight(gpu, check);
  if (wanted("light_shape")) ff7rt::test::CheckLightShape(gpu, check);
  if (wanted("lamp_draws")) ff7rt::test::CheckLampDraws(gpu, check, view_buffer, blocker(180, 4000 - 125), kWall);
  if (wanted("lamp_scan"))
    ff7rt::test::CheckLampScan(gpu, check, kWidth, kHeight, depth_textures[kWallDepth], view, kNearPlane, kTanX, kTanY,
                               scene({{kWallMesh}, {kOutwardBox, kWall + kBox, true, 250, true}}), kWall);
  const ff7rt::test::MemoryScenes rooms = {scene({{kWideRoom}, {kRoomOutside}}),
                                           scene({{kNarrowRoom}, {kRoomOutside}}),
                                           scene({{kThinRoom}}),
                                           scene({{kOpenRoom}, {kOpenOutside}}),
                                           kRoom * kTile,
                                           kTile};
  if (wanted("probe_memory")) ff7rt::test::CheckProbeMemory(gpu, check, view_buffer, rooms);
  if (wanted("shot_lights")) ff7rt::test::CheckShotLights(gpu, check, view_buffer, rooms);
  if (wanted("lighting"))
    ff7rt::test::CheckLighting(gpu, check, kWidth, kHeight, depth_textures[kWallDepth], view_buffer, no_sun_buffer,
                               lighting);
  // The same depth, now a skinned surface and a moving wall 220 cm away.
  // This goes through the compacted character kernels. The static probes
  // cannot see the wall, and a 100 cm visibility test alone would miss it.
  auto moving = lighting;
  moving.clear = scene({{kWallMesh, 1000}, {kWallMesh, 0, true, 0, true}});
  moving.blocked = scene({{kWallMesh, 1000}, {kWallMesh, 0, true, 0, true}, {kSheet, kWall - 220, true}});
  moving.card = scene({{kWallMesh, 1000}, {kWallMesh, 0, true, 0, true}, card(kCardGaps[0])});
  moving.near_card = scene({{kWallMesh, 1000}, {kWallMesh, 0, true, 0, true}, card(5)});
  moving.skin_card = scene({{kWallMesh, 1000}, {kWallMesh, 0, true, 0, true}, card(1)});
  moving.no_actor = scene({{kWallMesh, 1000}});
  if (wanted("player"))
    ff7rt::test::CheckPlayerLighting(gpu, check, kWidth, kHeight, depth_textures[kWallDepth], view_buffer, lighting,
                                     moving);
  // The direct light over time: a sheet 1 m before the wall, down to the picture's middle or `down` cm lower.
  const auto history_scene = [&](bool sheet_there, bool moves, float down) {
    std::vector<Placed> placed = {{kWallMesh}};
    if (sheet_there) placed.push_back({kSheet, kWall - 100, moves, 0, false, 4000 - down});
    return scene(placed);
  };
  for (const auto& [part, crowd] : {std::pair{"direct_history", false}, std::pair{"direct_history_crowd", true}}) {
    if (!wanted(part)) continue;
    ff7rt::test::CheckDirectHistory(gpu, check, kWidth, kHeight, depth_textures[kWallDepth], view, kTanX, kTanY,
                                    kNearPlane, kWall, history_scene, scene({{kWallMesh}, card(100)}),
                                    scene({{kWallMesh}, solid(100, true)}), crowd);
  }
  if (wanted("body_marks")) {
    constexpr float kGap = kWall - ff7rt::test::kMarksCard;
    ff7rt::test::CheckBodyMarks(
        gpu, check, kWidth, kHeight, view, kNearPlane,
        {scene({{kWallMesh}, card(kGap)}), scene({{kWallMesh}, {kCutSheet, kWall - kGap, true}})});
  }
  if (wanted("ray_lift")) {
    using namespace ff7rt::test;
    const auto at = [&](Mesh mesh, float before, bool prop = false) {  // of the far wall; the walls' own place is kWall
      return Placed{mesh, kLiftFar - before - (mesh == kSheet ? 0 : kWall), prop};
    };
    const D3D12_GPU_VIRTUAL_ADDRESS copy = scene({at(kWallMesh, 40)}), thin = scene({at(kWallMesh, kLiftThin)});
    const LiftScenes lifts = {{{"ours where it is drawn", scene({at(kWallMesh, 0)}), 0},
                               {"ours 2 mm before it", scene({at(kWallMesh, 0.2f)}), 0},
                               {"ours a centimetre before it", thin, kLiftThin},
                               {"ours 40 cm before it", copy, 40},
                               {"ours 40 cm behind it", scene({at(kWallMesh, -40)}), 0},
                               {"something 5 m before it", scene({at(kWallMesh, 500)}), 0},
                               {"a prop 40 cm before it", scene({at(kWallMesh, 0), at(kWallMesh, 40, true)}), 0},
                               {"a cut-out 40 cm before it", scene({at(kWallMesh, 0), at(kCutWall, 40)}), 0},
                               {"a face the game culls before it", scene({at(kWallMesh, 0), at(kSheet, 40)}), 40},
                               {"such a face before ours", scene({at(kWallMesh, 30), at(kSheet, 50)}), 30}},
                              copy,
                              scene({{kFloor, 0, false, 0, false, kLiftFloor + kLiftFloorOver}}),
                              scene({{kWallMesh, kLiftClosed - kWall}}),
                              scene({{kWallMesh, -kLiftStale}}),
                              thin,
                              scene({at(kWallMesh, -40),
                                     {kStrip, kLiftFar - kLiftFin, false, kLiftAside},
                                     {kStrip, kLiftFar - kLiftFin, false, -kLiftAside}}),
                              scene({at(kWallMesh, -40), {kWallMesh, kLiftFar - kLiftLow - kWall, false, 4000}}),
                              scene({at(kWallMesh, -40), {kWallMesh, kLiftFar - kLiftTall - kWall, false, 4000}})};
    static_assert(kLiftNear == kWall);
    CheckRayLift(gpu, check, kWidth, kHeight, view, kNearPlane, kTanX, kTanY, lifts);
  }
  const auto finish = [&]() {
    ff7rt::scene_fit::Shutdown();
    const UINT64 debug_errors = gpu.DebugErrors();
    check(debug_errors == 0, "the debug layer reports errors");
    std::printf("fit_seen: %d failed checks, %llu debug errors\n", check.wrong,
                static_cast<unsigned long long>(debug_errors));
    std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
    return check.wrong == 0 ? 0 : 1;
  };
  const bool fit = wanted("fit");
  if (!parts.empty() && taken + 1 != static_cast<size_t>(std::count(parts.begin(), parts.end(), ','))) {
    std::fprintf(stderr, "no such part among%s\n", parts.c_str());
    return 2;
  }
  if (!fit) return finish();
  Judged j = judge(alone, kWallDepth, 1);
  say("the wall alone", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && j.counts.through == 0, "the wall alone does not fit");
  j = judge(alone, kFarDepth, 1);
  say("the wall against a depth twice as far", j);
  check(j.counts.verdict != 0 && all(j, &C::nearer) && j.counts.through == 0 && rows_naming(j, 0) == kRows,
        "an environment's front face nearer than the game's depth is not counted nearer and named at every point");
  j = judge(alone, kWallDepth, 1);
  check(j.counts.verdict == 0 && all(j, &C::within), "the wall alone does not fit again");
  const uint32_t inside_before = j.counts.inside;

  // The camera inside a mesh's shell: its inside all back faces.
  const D3D12_GPU_VIRTUAL_ADDRESS in_shell = scene({{kWallMesh}, {kOutwardBox}});
  j = judge(in_shell, kWallDepth, 2);
  say("inside a shell of the environment's", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && all(j, &C::through) && j.counts.inside > inside_before &&
            rows_naming(j, 1) == kRows,
        "the camera inside an environment instance's shell: not fitting, or not every row naming it");
  j = judge(scene({{kWallMesh}, {kOutwardBox, 0, true}}), kWallDepth, 1);
  say("inside a prop's shell", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && all(j, &C::through) && rows_naming(j, kNoName) == kRows,
        "the camera inside a prop's shell: not fitting, not every point seen past it, or a row naming something");

  // The camera inside fronts: a prop's the game hides around its camera (the parasol's canopy); the environment's is
  // scenery of another place. That one judged twice over: the count of judgements with the camera inside a mesh
  // stands still between the two read back.
  const D3D12_GPU_VIRTUAL_ADDRESS in_prop = scene({{kWallMesh}, {kInwardBox, 0, true}});
  j = judge(in_prop, kWallDepth, 1);
  say("inside a prop's fronts", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && all(j, &C::through) && rows_naming(j, kNoName) == kRows,
        "the camera inside a prop's fronts: not fitting, not every point seen past it, or a row naming something");
  const D3D12_GPU_VIRTUAL_ADDRESS in_fronts = scene({{kWallMesh}, {kInwardBox}});
  const uint32_t inside_fronts = judge(in_fronts, kWallDepth, 2).counts.inside;
  j = judge(in_fronts, kWallDepth, 2);
  say("inside the environment's fronts", j);
  check(j.counts.verdict != 0 && all(j, &C::nearer) && j.counts.through == 0 && j.counts.inside == inside_fronts &&
            rows_naming(j, 1) == kRows,
        "the camera inside the environment's fronts: fitting, or not nearer and named at every point");

  // The game shows the box itself: the face is the surface, not one to pass.
  j = judge(in_shell, kBoxDepth, 2);
  say("a shell of the environment's the game shows from inside", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && j.counts.through == 0,
        "a back face at the game's own depth is not within at every point, or was passed");
  j = judge(in_prop, kBoxDepth, 1);
  say("a prop the game shows", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && j.counts.through == 0,
        "a prop at the game's own depth is not within at every point, or was passed");

  // A prop nearer than a depth our scene holds nothing at.
  j = judge(scene({{kWallMesh, 0, true}}), kFarDepth, 0);
  say("a prop before a depth we hold nothing at", j);
  check(j.counts.verdict != 0 && all(j, &C::no_hit) && all(j, &C::through),
        "a prop passed, with nothing of ours at the game's depth: fitting, or a hit counted");
  j = judge(alone, kWallDepth, 1);
  check(j.counts.verdict == 0 && all(j, &C::within), "the wall alone does not fit after that");

  // Sheets of the environment with their backs to the camera: eight are passed, the ninth is met.
  std::vector<Placed> sheets = {{kWallMesh}};
  for (int i = 0; i < 8; ++i) sheets.push_back({kSheet, 100.0f + 20.0f * static_cast<float>(i)});
  j = judge(scene(sheets), kWallDepth, 9);
  say("past eight backs", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && all(j, &C::through), "eight back faces are not all passed");
  sheets.push_back({kSheet, 300});
  j = judge(scene(sheets), kWallDepth, 10);
  say("past nine backs", j);
  check(j.counts.verdict != 0 && all(j, &C::nearer) && all(j, &C::through), "the ninth back face is not met");
  j = judge(alone, kWallDepth, 1);
  check(j.counts.verdict == 0 && all(j, &C::within), "the wall alone does not fit after the sheets");

  // The game's near plane: an opaque front nearer than it is clipped by the game's rasterizer (the wall's mesh again,
  // moved to 5 cm before the camera); one just beyond it is scenery in the way.
  j = judge(scene({{kWallMesh}, {kWallMesh, 5 - kWall}}), kWallDepth, 2);
  say("an opaque front nearer than the near plane", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && j.counts.through == 0 && rows_naming(j, kNoName) == kRows,
        "a face nearer than the game's near plane: not fitting, or met, passed or named");
  j = judge(scene({{kWallMesh}, {kWallMesh, 12 - kWall}}), kWallDepth, 2);
  say("an opaque front just beyond the near plane", j);
  check(j.counts.verdict != 0 && all(j, &C::nearer) && j.counts.through == 0 && rows_naming(j, 1) == kRows,
        "an opaque front beyond the near plane: fitting, or not nearer and named at every point");
  j = judge(alone, kWallDepth, 1);
  check(j.counts.verdict == 0 && all(j, &C::within), "the wall alone does not fit after the near plane's sheets");

  // Cut-out surfaces nearer than the game's depth: passed from either side, however many.
  const D3D12_GPU_VIRTUAL_ADDRESS cut_front = scene({{kWallMesh}, {kCutWall, 100 - kWall}});
  j = judge(cut_front, kWallDepth, 2);
  say("a cut-out sheet met from the front", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && all(j, &C::through) && rows_naming(j, 1) == kRows,
        "a cut-out surface's front nearer than the depth: not fitting, not passed at every point, or not named");
  j = judge(scene({{kWallMesh}, {kCutSheet, 100}}), kWallDepth, 2);
  say("a cut-out sheet met from behind", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && all(j, &C::through) && rows_naming(j, 1) == kRows,
        "a cut-out surface's back nearer than the depth: not fitting, not passed at every point, or not named");
  std::vector<Placed> cut_outs = {{kWallMesh}};
  for (int i = 0; i < 12; ++i) cut_outs.push_back({i % 2 == 0 ? kCutWall : kCutSheet, 0});
  for (int i = 0; i < 12; ++i)
    cut_outs[static_cast<size_t>(i) + 1].x = (100.0f + 20.0f * static_cast<float>(i)) - (i % 2 == 0 ? kWall : 0.0f);
  j = judge(scene(cut_outs), kWallDepth, 13);
  say("past twelve cut-out sheets", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && all(j, &C::through) && rows_naming(j, 1) == kRows,
        "twelve cut-out surfaces: not all passed, or the nearest of them not the one named");
  j = judge(scene({{kWallMesh}, {kCutWall, kBox - kWall}}), kBoxDepth, 2);
  say("a cut-out sheet the game shows", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && j.counts.through == 0 && rows_naming(j, kNoName) == kRows,
        "a cut-out surface at the game's own depth is not within at every point, or was passed or named");
  j = judge(cut_front, kWallDepth, 2, true);
  say("a cut-out sheet whose mask drops it", j);
  check(j.counts.verdict == 0 && all(j, &C::within) && j.counts.through == 0 && rows_naming(j, kNoName) == kRows,
        "a cut-out surface its mask drops everywhere: not fitting, or passed or named");

  // An opaque front stays in the way behind a cut-out surface; a cut-out surface behind it is not one passed.
  j = judge(scene({{kWallMesh}, {kCutWall, 100 - kWall}, {kWallMesh, 200 - kWall}}), kWallDepth, 3);
  say("an opaque front behind a cut-out sheet", j);
  check(j.counts.verdict != 0 && all(j, &C::nearer) && all(j, &C::through) && rows_naming(j, 2) == kRows,
        "an opaque front behind a cut-out surface: fitting, not nearer and named, or the cut-out not passed");
  j = judge(scene({{kWallMesh}, {kCutWall, 200 - kWall}, {kWallMesh, 100 - kWall}}), kWallDepth, 3);
  say("a cut-out sheet behind an opaque front", j);
  check(j.counts.verdict != 0 && all(j, &C::nearer) && j.counts.through == 0 && rows_naming(j, 2) == kRows,
        "a cut-out surface behind an opaque front: fitting, or counted as passed");
  j = judge(alone, kWallDepth, 1);
  check(j.counts.verdict == 0 && all(j, &C::within), "the wall alone does not fit at the end");
  // Deferred composite and water consumers may record different views in parallel.
  {
    using namespace ff7rt::probes;
    ViewBindings a{256, 512, 3, true, true}, b{768, 1024, 7, false, false};
    std::barrier rendezvous(2);
    auto matches = [](const ViewBindings& expected) {
      uint32_t count = 0;
      return CurrentBindings().constants == expected.constants && LastLamps(&count) == expected.lamps &&
             count == expected.count && BounceCacheOn() == expected.bounce;
    };
    const ViewScope outer(a);
    bool other = false;
    std::thread worker([&] {
      const ViewScope scope(b);
      rendezvous.arrive_and_wait();
      other = matches(b);
      rendezvous.arrive_and_wait();
    });
    rendezvous.arrive_and_wait();
    check(matches(a), "parallel composite changed the first view");
    rendezvous.arrive_and_wait();
    worker.join();
    check(other, "second view lost its lamps");
    {
      const ViewScope nested(b);
      check(matches(b), "water did not select the captured view");
    }
    check(matches(a), "water did not restore the composite view");
  }

  // Two lights in one list. The first view loses its composite. The second
  // commits only after recording its original draw. A mismatch always draws.
  auto check_direct = [&](bool fits) {
    using namespace ff7rt::scene_fit;
    auto* values = gpu.Upload(std::vector<uint32_t>{0, 1});
    auto* draws = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, 8, D3D12_RESOURCE_FLAG_NONE);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      check(!PrepareDirect(list, kDirectViews), "out-of-range direct bank");
      for (uint32_t i = 0; i < 2; ++i) {
        list->CopyBufferRegion(draws, i * 4, values, 0, 4);
        check(PrepareDirect(list, i), "direct fallback unavailable");
        BeginDirectDraw(list);
        list->CopyBufferRegion(draws, i * 4, values, 4, 4);
        EndDirectDraw(list);
      }
      CommitDirect(1);
    });
    const auto ran = gpu.ReadArray<uint32_t>(draws, 2);
    check(ran[0] == 1 && ran[1] == (fits ? 0u : 1u), "direct draw fallback disagrees with composite or fit");
    draws->Release();
    values->Release();
  };
  check_direct(true);
  judge(alone, kFarDepth, 1);
  check_direct(false);

  // Hold the first list across a wrap. Neither its bytes nor a later completed
  // result can be reused before the manager has drained them in recording order.
  namespace fit_pass = ff7rt::scene_fit;
  fit_pass::Inputs live;
  live.depth = heap->GetGPUDescriptorHandleForHeapStart();
  live.depth.ptr += UINT64{static_cast<UINT>(kWallDepth)} * increment;
  live.view = view_buffer->GetGPUVirtualAddress();
  live.tlas = alone;
  live.records = live.uv_soup = live.masks = nothing->GetGPUVirtualAddress();
  live.environment_instances = 1;
  live.scene_serial = 17;
  auto record = [&](ID3D12GraphicsCommandList* list, uint32_t id) {
    list->SetDescriptorHeaps(1, &heap);
    live.frame = id;
    return fit_pass::Record(list, live, list);
  };
  fit_pass::Named result;
  for (unsigned cycle = 0; cycle < 2; ++cycle) {
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* delayed = nullptr;
    gpu.NewList(&allocator, &delayed);
    check(record(delayed, 1), "no first feedback slot");
    check(SUCCEEDED(delayed->Close()), "closing delayed feedback list");
    for (uint32_t id = 2; id <= 9; ++id)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        check(record(list, id) == (id <= 8), "unexpected feedback capacity");
        fit_pass::EndRecording(list, true);
      });
    check(!fit_pass::TakeNamed(&result), "feedback passed a missing predecessor");
    fit_pass::EndRecording(delayed, cycle != 0);
    if (cycle) {
      check(!fit_pass::TakeNamed(&result), "feedback consumed before GPU completion");
      ID3D12CommandList* lists[] = {delayed};
      gpu.queue()->ExecuteCommandLists(1, lists);
      gpu.WaitIdle();
    }
    delayed->Release();
    allocator->Release();
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      check(record(list, 10) == (cycle == 0), "completed unread feedback overwritten or abandoned slot blocked");
      fit_pass::EndRecording(list, true);
    });
    for (uint32_t id = cycle ? 1 : 2; id <= 8; ++id)
      check(fit_pass::TakeNamed(&result) && result.serial == 17 && result.frame == id, "lost or reordered feedback");
    if (!cycle) check(fit_pass::TakeNamed(&result) && result.frame == 10, "discarded slot never recovered");
    check(!fit_pass::TakeNamed(&result), "duplicate live feedback");
  }
  return finish();
}
