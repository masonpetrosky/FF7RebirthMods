// Where a pixel's rays start when our copy of its surface is not where the game draws it (src/indirect/ray_lift.hlsl;
// src/lighting/surface_rays.hlsli, OverOurs), on fit_seen_test's camera, in a view that is only part of its textures
// and no whole number of words wide:
//   - a wall 30 m off, ours before it, behind it, beyond reach, or another thing in its place: a prop, a cut-out, a
//     face the game culls, that face with our copy behind it. The rays start just over our face or, as they were, over
//     the drawn one;
//   - a floor that runs away from the camera, ours 30 cm over it: over ours, straight up, wherever that is in reach;
//     and with a shading normal that leans away from the camera the sun's rays and the lamps' over ours all the same;
//   - the side of a passage our copy has closed: up its normal is still inside, so the start is where the camera's ray
//     met our face;
//   - a strip of our copy's that stands on the wall like a fin, a pixel or two wide in the picture, its front or its
//     back to the camera, and a step a few pixels high: no column of pixels there is left in their shade. A step many
//     pixels high keeps the shade at its foot;
//   - one pixel in four asks first (asks_first.hlsli): each of these views is marked in four frames, and what the first
//     of them finds by itself is counted, of the walls and of the fins;
//   - hair, leaves and the sky are left alone, and so is the whole view when no lifts are asked for;
//   - the sun, a lamp and the ambient occlusion of the ray tracing mode, by the shipped shaders: with our copy of a
//     wall 8 cm before the drawn one all of them arrive, and none without the lifts. The ambient occlusion's rays,
//     which start the lowest, also with ours 1 cm before a wall 30 m off. (Path tracing: player_lighting.hpp.)
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "direct/screen_pass.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kAoTraceMarks.h"
#include "kLocalVisibilityMarks.h"
#include "kRayStart.h"
#include "kSunVisibilityMarks.h"
#include "textures.hpp"

namespace ff7rt::test {

inline constexpr float kLiftFar = 3000, kLiftNear = 500;        // cm to the drawn walls
inline constexpr float kLiftFloor = -170, kLiftFloorOver = 30;  // the drawn floor's height; ours over it
inline constexpr float kLiftSide = 300, kLiftClosed = 2000;     // a passage's side; our wall across it
inline constexpr float kLiftStale = 8;                          // ours before the near wall
inline constexpr float kLiftThin = 1;  // ours before the far wall, over the ambient occlusion's start alone
inline constexpr float kLiftFin = 40, kLiftAside = 2000;  // the fins on the far wall: their height, and how far aside
inline constexpr float kLiftLow = 10, kLiftTall = 100;    // the steps on it, from the picture's middle to the right
inline constexpr float kLiftNarrow = 10;                  // how much narrower the view of those is: 2.4 cm a pixel
struct LiftScenes {
  struct Wall {
    const char* name;
    D3D12_GPU_VIRTUAL_ADDRESS tlas;
    float over;  // our face's distance from the drawn wall, toward the camera; 0: the rays start as they did
  };
  std::vector<Wall> walls;                                     // before kLiftFar
  D3D12_GPU_VIRTUAL_ADDRESS copy, floor, closed, stale, thin;  // the first wall with a lift; the others
  D3D12_GPU_VIRTUAL_ADDRESS fins, low, tall;
};

inline void CheckRayLift(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, std::vector<float> view,
                         float near_plane, float wide_x, float wide_y, const LiftScenes& scenes) {
  using Microsoft::WRL::ComPtr;
  using screen::Kind;
  constexpr uint32_t kLeft = 5, kTop = 3;
  const uint32_t view_width = width - 9, view_height = height - 7, pixels = view_width * view_height;
  float tan_x = wide_x, tan_y = wide_y;
  float* size = view.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE / 4;
  size[0] = static_cast<float>(view_width), size[1] = static_cast<float>(view_height);
  size[2] = 1 / size[0], size[3] = 1 / size[1];
  view[FF7RT_VIEW_RECT_MIN / 4] = kLeft;
  view[FF7RT_VIEW_RECT_MIN / 4 + 1] = kTop;
  ComPtr<ID3D12Resource> view_buffer, dummy, light, out;
  const auto look = [&](float narrower) {
    view[FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD / 4 + 0 * 4 + 1] = tan_x = wide_x / narrower;
    view[FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD / 4 + 1 * 4 + 2] = tan_y = wide_y / narrower;
    view_buffer.Attach(gpu.Upload(view));
  };
  look(1);
  dummy.Attach(gpu.Upload(std::vector<uint32_t>(64)));
  std::vector<float> rows(28);
  rows[7] = 1.0f / 2000;  // a point light at the camera, 20 m radius
  rows[12] = -1;          // a sun in the -X direction
  rows[20] = -2;          // no spot cone
  light.Attach(gpu.Upload(rows));
  out.Attach(gpu.Uav(size_t{pixels} * 48));

  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  const auto moving = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  const D3D12_DESCRIPTOR_RANGE1 range = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  std::vector<D3D12_ROOT_PARAMETER1> params = {compute::RootTable(&range)};
  for (UINT i = 3; i <= 6; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0, none));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, moving));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 0, moving));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));
  params.push_back(compute::RootConstants(0, 99, screen::kConstants));
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(gpu.device, params, "the rays' starts", &error));
  const auto pipeline = [&](const auto& shader) {
    ComPtr<ID3D12PipelineState> made;
    if (root)
      made.Attach(compute::MakePipeline(gpu.device, root.Get(), shader, sizeof(shader), "a ray's start", &error));
    return made;
  };
  const ComPtr<ID3D12PipelineState> starts = pipeline(kRayStart), sun = pipeline(kSunVisibilityMarks),
                                    lamp = pipeline(kLocalVisibilityMarks), ao = pipeline(kAoTraceMarks);
  if (!starts || !sun || !lamp || !ao || !out || !light || !dummy) {
    check(false, "the ray lifts' test: " + error);
    return;
  }

  // The camera's ray through a pixel of the view, 1 cm ahead along it.
  const auto way = [&](uint32_t x, uint32_t y, float d[3]) {
    d[0] = 1;
    d[1] = ((static_cast<float>(x) + 0.5f) / static_cast<float>(view_width) * 2 - 1) * tan_x;
    d[2] = (1 - (static_cast<float>(y) + 0.5f) / static_cast<float>(view_height) * 2) * tan_y;
  };
  // What the game draws: how far ahead at each pixel (0: the sky), one normal, and a shading model by the pixel's
  // column.
  struct Picture {
    std::function<float(const float d[3])> ahead;
    float normal[3];
    std::function<uint8_t(uint32_t x)> model;
  };
  struct Seen {
    float surface[3], drawn, place[3], unused, lit[3], unused_too;
  };
  // The view marked with or without the lifts, then `with` run over it into `out`; what it left, and the lifts counted:
  // in the last of its four frames, and in the first after a view without any.
  uint32_t lifted = 0, at_first = 0;
  const auto run = [&](const Picture& picture, D3D12_GPU_VIRTUAL_ADDRESS tlas, bool lifts, ID3D12PipelineState* with,
                       const uint32_t constants[screen::kConstants]) {
    const size_t n = size_t{width} * height;
    std::vector<uint8_t> depth(4 * n), normal(4 * n), material(4 * n);
    for (uint32_t y = 0; y < view_height; ++y)
      for (uint32_t x = 0; x < view_width; ++x) {
        const size_t at = 4 * (size_t{y + kTop} * width + x + kLeft);
        float d[3];
        way(x, y, d);
        const float ahead = picture.ahead(d), device = ahead > 0 ? near_plane / ahead : 0;
        std::memcpy(&depth[at], &device, 4);
        for (int k = 0; k < 3; ++k)
          normal[at + k] = static_cast<uint8_t>(std::lround((picture.normal[k] * 0.5f + 0.5f) * 255));
        material[at + 3] = picture.model ? picture.model(x) : uint8_t{1};
      }
    ComPtr<ID3D12Resource> textures[3];
    textures[0].Attach(PixelTexture(gpu, depth, width, height, DXGI_FORMAT_R32_FLOAT));
    textures[1].Attach(PixelTexture(gpu, normal, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
    textures[2].Attach(PixelTexture(gpu, material, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
    ComPtr<ID3D12DescriptorHeap> heap;
    const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (!textures[0] || !textures[1] || !textures[2] ||
        FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
      check(false, "the ray lifts' test: a view");
      return;
    }
    const UINT stride = gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
    for (UINT i = 0; i < 3; ++i) {
      D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
      h.ptr += size_t{i} * stride;
      gpu.device->CreateShaderResourceView(textures[i].Get(), nullptr, h);
    }
    scene_fit::MarkInputs in;
    in.depth = heap->GetGPUDescriptorHandleForHeapStart();
    in.gbuffer_b = {in.depth.ptr + 2 * stride};
    in.view = view_buffer->GetGPUVirtualAddress();
    in.width = view_width;
    in.height = view_height;
    in.tlas = tlas;
    in.records = in.uv_soup = in.masks = dummy->GetGPUVirtualAddress();
    if (lifts) in.gbuffer_a = {in.depth.ptr + stride};
    const auto counted = [&] {
      return gpu.ReadArray<uint32_t>(scene_fit::Buffer(), scene_fit::kWords)[FF7RT_RAY_LIFTS_SUM];
    };
    constexpr uint32_t kFrames = 4;
    uint32_t before = 0;
    for (in.frame = 0; in.frame < kFrames; ++in.frame) {
      if (in.frame == 0) {  // no lifts of the picture before
        const std::vector<uint8_t> none(scene_fit::BufferBytes(view_width, view_height));
        ComPtr<ID3D12Resource> zeros;
        zeros.Attach(gpu.Upload(none));
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->CopyBufferRegion(scene_fit::Buffer(), 0, zeros.Get(), 0, none.size());
        });
      }
      before = counted();
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, heap.GetAddressOf());
        scene_fit::RecordMarks(list, in);
      });
      if (in.frame == 0) at_first = counted() - before;
    }
    lifted = counted() - before;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, heap.GetAddressOf());
      list->SetComputeRootSignature(root.Get());
      list->SetPipelineState(with);
      list->SetComputeRootDescriptorTable(0, in.depth);
      list->SetComputeRootShaderResourceView(1, tlas);
      for (UINT i = 2; i <= 4; ++i) list->SetComputeRootShaderResourceView(i, dummy->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(5, out->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(6, scene_fit::Address());
      list->SetComputeRootConstantBufferView(7, view_buffer->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(8, light->GetGPUVirtualAddress());
      list->SetComputeRoot32BitConstants(9, screen::kConstants, constants, 0);
      list->Dispatch((view_width + 7) / 8, (view_height + 7) / 8, 1);
    });
  };
  const auto places = [&](const Picture& picture, D3D12_GPU_VIRTUAL_ADDRESS tlas, bool lifts = true) {
    const uint32_t constants[screen::kConstants] = {};
    run(picture, tlas, lifts, starts.Get(), constants);
    return gpu.ReadArray<Seen>(out.Get(), pixels);
  };
  // What a pixel's start is over: a face of ours `over` cm before the drawn surface along `normal`, no farther over it
  // than the lifts' steps of 9% and a millimetre (and what else leaves its height open, `loose` times it), and straight
  // up; or nothing, the drawn surface itself.
  const auto moved = [](const Seen& s) { return std::memcmp(s.surface, s.place, sizeof(s.surface)) != 0; };
  const auto right_over = [](const Seen& s, const float normal[3], float over, float loose = 1) {
    float up = 0, aside = 0;
    for (int k = 0; k < 3; ++k) up += (s.place[k] - s.surface[k]) * normal[k];
    for (int k = 0; k < 3; ++k) aside += std::pow(s.place[k] - s.surface[k] - up * normal[k], 2.0f);
    return up >= over / loose - 0.05f && up <= over * loose * 1.095f + 0.15f && std::sqrt(aside) <= 0.02f * up + 0.05f;
  };

  // The pixels whose lifts pixel `i` takes into account, itself among them.
  const auto round_it = [&](uint32_t i, auto&& each) {
    const int x = static_cast<int>(i % view_width), y = static_cast<int>(i / view_width);
    for (int ring = 1; ring <= FF7RT_RAY_LIFT_SPREAD; ring *= 2)
      for (int dy = -ring; dy <= ring; dy += ring)
        for (int dx = -ring; dx <= ring; dx += ring) {
          const int u = x + dx, v = y + dy;
          if (u >= 0 && v >= 0 && u < static_cast<int>(view_width) && v < static_cast<int>(view_height))
            each(static_cast<uint32_t>(v) * view_width + static_cast<uint32_t>(u));
        }
  };
  const auto inside = [&](const std::vector<int>& kind, uint32_t i) {  // all of them of its own kind
    bool same = true;
    round_it(i, [&](uint32_t j) { same = same && kind[j] == kind[i]; });
    return same;
  };

  const Picture wall = {[](const float*) { return kLiftFar; }, {-1, 0, 0}, {}};
  for (const LiftScenes::Wall& w : scenes.walls) {
    const auto seen = places(wall, w.tlas);
    uint32_t off = 0, wrong = 0;
    for (const Seen& s : seen) {
      off += moved(s);
      wrong += w.over > 0 ? !right_over(s, wall.normal, w.over) : moved(s);
    }
    std::printf("Ray starts, a wall with %s: %u of %u over ours (%u in the first frame), %u wrong\n", w.name, off,
                pixels, at_first, wrong);
    check(seen.size() == pixels && wrong == 0, std::string("the rays' starts at a wall with ") + w.name);
    check(lifted == off && at_first == off, std::string("the lifts counted at a wall with ") + w.name);
  }

  // The floor. By the pass's own words: a face is found where the camera's ray meets it within its reach.
  const Picture floor = {[](const float d[3]) { return d[2] < 0 ? kLiftFloor / d[2] : 0.0f; }, {0, 0, 1}, {}};
  const auto length = [](const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
  constexpr float kNormalStep = 0.006f;  // what a G-buffer normal's eight bits leave open of a slope
  const auto reach = [](float distance, float slope) {
    const float highest = std::clamp(FF7RT_RAY_LIFT_PART * distance, FF7RT_RAY_LIFT_NEAR, FF7RT_RAY_LIFT_FAR);
    return std::min(highest / std::max(slope, FF7RT_RAY_LIFT_SLOPE), 0.5f * distance);
  };
  const auto within = [&](float met, float distance, float slope) {
    return met < 0.99f * reach(distance, slope + kNormalStep);
  };
  const auto past = [&](float met, float distance, float slope) {
    return met > 1.01f * reach(distance, slope - kNormalStep);
  };
  {
    const auto seen = places(floor, scenes.floor);
    uint32_t in_reach = 0, beyond = 0, wrong = 0;
    std::vector<int> kind(seen.size());
    for (size_t i = 0; i < seen.size(); ++i) {
      if (seen[i].drawn == 0) continue;
      const float distance = length(seen[i].surface), slope = -kLiftFloor / distance, met = kLiftFloorOver / slope;
      kind[i] = within(met, distance, slope) ? 1 : past(met, distance, slope) ? 2 : 3;
    }
    for (uint32_t i = 0; i < seen.size(); ++i) {
      const Seen& s = seen[i];
      if (s.drawn == 0) {
        wrong += moved(s);
        continue;
      }
      if (!inside(kind, i)) continue;
      const float slope = -kLiftFloor / length(s.surface);
      if (kind[i] == 1) {
        ++in_reach;
        // (Its height by the normal, which SeenNormal turns to the camera by 0.02 at the least.)
        const float loose = (std::max(slope, 0.02f) + kNormalStep) / slope;
        wrong += !right_over(s, floor.normal, kLiftFloorOver, loose);
      } else if (kind[i] == 2) {
        ++beyond;
        wrong += moved(s);
      }
    }
    std::printf("Ray starts, a floor with ours %.0f cm over it: %u in reach, %u not, %u wrong\n", kLiftFloorOver,
                in_reach, beyond, wrong);
    check(in_reach > pixels / 20 && beyond > pixels / 20 && wrong == 0, "the rays' starts over a floor");
  }
  // The same with a normal map's normal, 20 degrees away from the camera: no surface is seen from there, and it is bent
  // back (SeenNormal) where the lift is measured and where it is taken alike.
  {
    const Picture leaning = {floor.ahead, {0.342f, 0, 0.940f}, {}};
    const auto seen = places(leaning, scenes.floor);
    uint32_t leans = 0, under = 0;
    float lowest = kLiftFloorOver;
    std::vector<int> kind(seen.size());
    for (size_t i = 0; i < seen.size(); ++i) {
      if (seen[i].drawn == 0) continue;
      const float distance = length(seen[i].surface), slope = -kLiftFloor / distance;
      kind[i] = within(kLiftFloorOver / slope, distance, 0) && slope < 0.3f ? 1 : 2;
    }
    for (uint32_t i = 0; i < seen.size(); ++i) {
      if (kind[i] != 1 || !inside(kind, i)) continue;
      ++leans;
      const float up = seen[i].lit[2] - seen[i].surface[2];
      under += up < kLiftFloorOver - 0.05f;
      lowest = std::min(lowest, up);
    }
    std::printf(
        "Ray starts, that floor with a normal that leans away: %u pixels, %u under ours, the lowest %.1f of %.0f cm\n",
        leans, under, lowest, kLiftFloorOver);
    check(leans > pixels / 20 && under == 0, "the sun's rays start under our floor where a normal leans away");
  }

  // The passage's side, seen past the end of our wall across it: straight off the side is behind that wall too.
  const Picture side = {[](const float d[3]) { return d[1] > 0 ? kLiftSide / d[1] : 0.0f; }, {0, -1, 0}, {}};
  {
    const auto seen = places(side, scenes.closed);
    uint32_t in_reach = 0, wrong = 0;
    std::vector<int> kind(seen.size());
    std::vector<float> met(seen.size());  // from the side back to our wall, on the camera's ray
    for (size_t i = 0; i < seen.size(); ++i) {
      const Seen& s = seen[i];
      if (s.drawn == 0) continue;
      const float distance = length(s.surface), slope = kLiftSide / distance;
      met[i] = distance * (1 - kLiftClosed / std::max(s.surface[0], 1.0f));
      kind[i] = met[i] < 0                                      ? 1
                : met[i] > 5 && within(met[i], distance, slope) ? 2
                : past(met[i], distance, slope)                 ? 3
                                                                : 4;
    }
    for (uint32_t i = 0; i < seen.size(); ++i) {
      const Seen& s = seen[i];
      if (s.drawn == 0) {
        wrong += moved(s);
        continue;
      }
      // The highest lift it may take, and a pixel's width more (both on the camera's ray).
      float most = 0;
      round_it(i, [&](uint32_t j) {
        if (kind[j] == 2 || kind[j] == 4) most = std::max(most, met[j]);
      });
      if (most == 0) {
        wrong += moved(s);
        continue;
      }
      const uint32_t next = i % view_width == 0 ? i + 1 : i - 1;
      most += std::abs(s.surface[0] - seen[next].surface[0]) * length(s.surface) / kLiftSide;
      wrong += s.place[0] < s.surface[0] - 1.1f * most - 2.5f;
      if (kind[i] == 2) {
        ++in_reach;
        wrong += s.place[0] > kLiftClosed + 0.05f;
      }
    }
    std::printf("Ray starts, a passage our copy has closed: %u behind it in reach, %u wrong\n", in_reach, wrong);
    check(in_reach > 100 && wrong == 0, "the rays' starts behind a wall of ours");
  }

  // What is a few pixels wide: how much of the ambient light arrives at each column of the far wall's pixels.
  const auto columns = [&](D3D12_GPU_VIRTUAL_ADDRESS tlas, bool lifts) {
    screen::Inputs in;
    in.kind = Kind::kAo;
    in.ao_white = true;
    in.ao_rays = 1;
    uint32_t constants[screen::kConstants];
    screen::PackConstants(in, constants);
    constants[4] = view_width;
    run(wall, tlas, lifts, ao.Get(), constants);
    const auto open = gpu.ReadArray<float>(out.Get(), pixels);
    std::vector<float> mean(view_width);
    for (uint32_t i = 0; i < pixels; ++i) mean[i % view_width] += open[i] / static_cast<float>(view_height);
    return mean;
  };
  // The darkest column of those that show the far wall from `from` to `to` cm aside.
  const auto darkest = [&](const std::vector<float>& mean, float from, float to) {
    float least = 1;
    for (uint32_t x = 0; x < view_width; ++x) {
      float d[3];
      way(x, 0, d);
      if (d[1] * kLiftFar >= from && d[1] * kLiftFar <= to) least = std::min(least, mean[x]);
    }
    return least;
  };
  {
    const auto with = columns(scenes.fins, true);
    std::printf("Fins of ours: %u pixels before them, %u found in the first frame\n", lifted, at_first);
    check(lifted > 0 && at_first > lifted * 9 / 10, "fins found in the first frame");
    const auto without = columns(scenes.fins, false);
    for (const float way_aside : {1.0f, -1.0f}) {
      const float from = way_aside * kLiftAside - 300, to = way_aside * kLiftAside + 300;
      std::printf(
          "Beside a fin of ours on the wall, its %s to the camera: the darkest column has %.3f of the ambient light, "
          "%.3f without the lifts\n",
          way_aside > 0 ? "front" : "back", darkest(with, from, to), darkest(without, from, to));
      check(darkest(with, from, to) > 0.9f && darkest(without, from, to) < 0.7f, "a fin of ours leaves a dark line");
    }
  }
  look(kLiftNarrow);
  {
    const auto with = columns(scenes.low, true), without = columns(scenes.low, false);
    std::printf(
        "Beside a step of ours %.0f cm high (%.1f pixels): the darkest column has %.3f, %.3f without the lifts\n",
        kLiftLow, kLiftLow / (2 * tan_x * kLiftFar / static_cast<float>(view_width)), darkest(with, -60, 60),
        darkest(without, -60, 60));
    check(darkest(with, -60, 60) > 0.85f && darkest(without, -60, 60) < 0.1f, "a low step of ours leaves a dark line");
    const auto seen = places(wall, scenes.tall);
    uint32_t foot = 0, over = 0, wrong = 0;
    for (const Seen& s : seen) {
      if (s.surface[1] < -1) {
        ++foot;
        wrong += moved(s);
      } else if (s.surface[1] > 1) {
        ++over;
        wrong += !moved(s) || s.place[0] > kLiftFar - kLiftTall + 0.05f;
      }
    }
    std::printf("A step of ours %.0f cm high: %u pixels at its foot, %u over it, %u wrong\n", kLiftTall, foot, over,
                wrong);
    check(foot > pixels / 3 && over > pixels / 3 && wrong == 0, "the rays' starts at a tall step");
  }
  look(1);

  // By what the game draws there.
  {
    static constexpr uint8_t kModels[] = {0, 1, 2, 3, 5, 6, 7, 8, 9};
    const auto model = [](uint32_t x) { return kModels[x / 8 % std::size(kModels)]; };
    const Picture kinds = {[](const float d[3]) { return d[2] > 0.4f ? 0.0f : kLiftFar; }, {-1, 0, 0}, model};
    const auto seen = places(kinds, scenes.copy);
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < seen.size(); ++i) {
      const uint8_t kind = model(i % view_width);
      wrong += moved(seen[i]) != (seen[i].drawn != 0 && kind != 6 && kind != 7);
    }
    check(wrong == 0, "the rays' starts on hair, on leaves or in the sky: " + std::to_string(wrong));
  }
  // Not asked for: none, whatever the last view's were.
  {
    const auto seen = places(wall, scenes.copy, false);
    const auto off = std::count_if(seen.begin(), seen.end(), moved);
    check(off == 0 && lifted == 0, "lifts nobody asked for: " + std::to_string(off));
  }

  // What arrives at a wall, ours a little before it.
  const Picture near_wall = {[](const float*) { return kLiftNear; }, {-1, 0, 0}, {}};
  struct Pass {
    const char* name;
    Kind kind;
    ID3D12PipelineState* pipeline;
    const Picture& picture;
    D3D12_GPU_VIRTUAL_ADDRESS tlas;
    float before;
  };
  for (const Pass& pass : {Pass{"the sun", Kind::kSun, sun.Get(), near_wall, scenes.stale, kLiftStale},
                           Pass{"a lamp", Kind::kLocal, lamp.Get(), near_wall, scenes.stale, kLiftStale},
                           Pass{"the ambient light", Kind::kAo, ao.Get(), near_wall, scenes.stale, kLiftStale},
                           Pass{"the ambient light", Kind::kAo, ao.Get(), wall, scenes.thin, kLiftThin}}) {
    float arrives[2] = {};
    for (const bool lifts : {false, true}) {
      screen::Inputs in;
      in.kind = pass.kind;
      in.ao_white = in.sun_disc = in.local_soft = true;
      in.ao_rays = 1;
      uint32_t constants[screen::kConstants];
      screen::PackConstants(in, constants);
      constants[4] = view_width;
      run(pass.picture, pass.tlas, lifts, pass.pipeline, constants);
      const auto left = gpu.ReadArray<uint32_t>(out.Get(), pixels);
      double sum = 0;
      for (const uint32_t word : left) {
        float open = 0;
        std::memcpy(&open, &word, 4);  // (the shadows' code: 255 where the ray arrives, sun_shadow.hlsl)
        sum += pass.kind == Kind::kAo ? open : word == 255 ? 1.0 : 0.0;
      }
      arrives[lifts] = static_cast<float>(sum / pixels);
    }
    std::printf("With our copy %.0f cm before a wall, %s arrives at %.3f of it, %.3f without the lifts\n", pass.before,
                pass.name, arrives[1], arrives[0]);
    check(arrives[1] > 0.999f && arrives[0] < 0.05f, std::string("what arrives of ") + pass.name);
  }
}

}  // namespace ff7rt::test
