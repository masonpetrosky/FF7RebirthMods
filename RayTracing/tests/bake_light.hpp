// The daylight by place (src/bake_light.hlsli), in a grid of the bake made here: a cave, a room by day, what lies
// between it and the day, a porch, the sunlit ground outside and a place the game has no bake for, along x. And what a
// ray shows of the light on a surface there (src/fill_light.hlsli, SeenLight).
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

#include "bake_cells.hpp"
#include "compute.hpp"
#include "gpu.hpp"
#include "kBakeLight.h"
#include "sky_buffer.hpp"

namespace ff7rt::test {

inline void CheckBakeLight(Gpu& gpu, Checks& check) {
  using Microsoft::WRL::ComPtr;
  constexpr float kOpenNits = 20000, kCap = 2, kShut = 1e-2f, kOpen = 1e-1f;
  constexpr float kCave = 0.5f, kRoom = 60, kBetween = 632.4555f, kPorch = 3000,
                  kGround = 8000;  // (between: half open)
  constexpr float kPorchsEnd = (kPorch + kBetween) / 2;
  constexpr float kSunMore = 64, kRare = 1.0f / 64;  // the rule's own kSunGives and kDayRare
  constexpr float kLeast = 1, kUnder = 1.0f / 3, kLeft = 0.05f, kBounced = 1.5f;
  const std::vector<uint8_t> bytes = MakeBakeGrid(
      kOpenNits, kCap, kShut, kOpen,
      [&](uint32_t level, const float at[3], float nits[6]) {
        const float x = at[0];
        const float all = level == 1  ? kCave
                          : x < -3200 ? 0
                          : x < -1600 ? kCave
                          : x < 0     ? kRoom
                          : x < 1600  ? kBetween
                          : x < 3200  ? kPorch
                                      : kGround;
        for (int i = 0; i < 6; ++i) nits[i] = all;
        if (level == 0 && at[2] > 800 && x < -1600 && x >= -3200)
          nits[0] = kPorch;  // the cave's upper part: open to +x
      },
      kLeast);
  struct Query {
    float at[3], nits, along[3];
    float mirror = 0;  // how far it is a mirror's ray
    float there[3];
    float brings = 0;  // the daylight our scene brings from the ray's side (nits)
    float normal[3];
    float day = 1;     // how much of that light is the day's
    float lamps = 0;   // the other light our scene brings from that side (nits)
    float moving = 0;  // whether the surface there is a character's
  };
  static_assert(sizeof(Query) == 72);
  struct Case {
    const char* name;
    Query query;
    float sky, sun, through, level;  // what is right
    float shown = -1;                // the light on the surface there as the ray shows it (-1: as it is)
    float day = -1, comes = -1;      // how much of that is the day's, and what comes of it, not lifted (-1: any)
  };
  // The sky over half of a side, over a fifth, and over so little that it brings no more than the bake has.
  constexpr float kHalf = 2500, kFifth = 1000, kLittle = 0.9f;
  const float half = kCap * kCave / kHalf, fifth = kCap * kCave / kFifth, ray = kCap * kCave / (kRare * 5000);
  const float between = std::sqrt(kCap * kBetween / kHalf);
  // (The sun's part in all of these: on a surface that would give `nits` of it back along the ray.)
  const float sun_cave = kSunMore * kCave / 5000, sun_between = std::min(1.0f, std::sqrt(kSunMore * kBetween / 5000));
  // A light brighter than the place it comes to lifts itself to kLeast of the bake there, by five stops at the most:
  // none under two stops brighter by the bake, whole from four on. (The stops the grid keeps of a level, one of 254.)
  constexpr float kFloor = bake_grid::kGridFloor, kStep = bake_grid::kGridStops / 254.0f;
  const auto stops = [](float nits) { return std::round((std::log2(nits) + kFloor) / kStep) * kStep - kFloor; };
  const auto step = [](float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
  };
  const float in_room = stops(kRoom), in_between = stops(kBetween), in_open = std::log2(kOpenNits);
  const float shut_between = 1 - step(std::log2(kShut), std::log2(kOpen), in_between - in_open);
  const auto lifted = [&](float place, float shut, float brings, float from, float lamps = 0) {
    const float wanting = std::max(kLeast * std::exp2(place) - lamps, 1e-9f);
    return std::exp2(shut * step(2, 4, from - place) * std::clamp(std::log2(wanting / brings), 0.0f, 5.0f));
  };
  const Case cases[] = {
      {"the cave, half of it open",
       {{-2400, 50, 50}, 5000, {0, 1, 0}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}},
       half,
       sun_cave,
       half,
       kCave},
      {"the cave, a gate",
       {{-2400, 50, 50}, 5000, {0, 1, 0}, 0, {4800, 50, 50}, kFifth, {0, 0, 1}},
       fifth,
       sun_cave,
       fifth,
       kCave},
      {"the cave, an opening no probe has seen",
       {{-2400, 50, 50}, 5000, {0, 1, 0}, 0, {4800, 50, 50}, kLittle, {0, 0, 1}},
       ray,
       sun_cave,
       ray,
       kCave},
      {"the cave, a dim ray through a crack",
       {{-2400, 50, 50}, 50, {0, 1, 0}, 0, {4800, 50, 50}, kLittle, {0, 0, 1}},
       1,
       sun_cave * 100,
       1,
       kCave},
      {"the cave, as dim a ray as the bake",
       {{-2400, 50, 50}, 0.9f, {0, 1, 0}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}},
       1,
       1,
       1,
       kCave},
      // (Of a surface's light only the part that began as the day's is held, wherever it stands.)
      {"the cave, a lamp's light in it",
       {{-2400, 50, 50}, 3000, {0, -1, 0}, 0, {-1800, 50, 50}, kHalf, {0, 1, 0}, 0},
       half,
       sun_cave * 5 / 3,
       1,
       kCave},
      {"the cave, the day off a wall in it",
       {{-2400, 50, 50}, 3000, {0, -1, 0}, 0, {-1800, 50, 50}, kHalf, {0, 1, 0}, 1},
       half,
       sun_cave * 5 / 3,
       half,
       kCave},
      {"the cave, a quarter of it the day's",
       {{-2400, 50, 50}, 100, {0, 0, 1}, 0, {800, 50, 50}, kHalf, {0, 1, 0}, 0.25f},
       kCap * kCave / 100,
       sun_cave * 50,
       0.75f + 0.25f * kCap * kCave / 25,
       kCave},
      {"between",
       {{800, 50, 50}, 5000, {0, 0, 1}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}},
       between,
       sun_between,
       between,
       kBetween},
      {"the porch", {{2400, 50, 50}, 5000, {0, 0, 1}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}}, 1, 1, 1, kPorch},
      {"no bake there", {{-4800, 50, 50}, 5000, {0, 0, 1}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}}, 1, 1, 1, 0},
      {"the cave, a place with no bake",
       {{-2400, 50, 50}, 5000, {0, 0, 1}, 0, {-4800, 50, 50}, kHalf, {0, 0, 1}},
       half,
       sun_cave,
       half,
       kCave},
      {"past the fine grid",
       {{12000, 50, 50}, 5000, {0, 0, 1}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}},
       half,
       sun_cave,
       half,
       kCave},
      {"past both", {{60000, 50, 50}, 5000, {0, 0, 1}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}}, 1, 1, 1, 0},
      // (The sun comes in where a side of the place is bright, whichever.)
      {"the cave's window side",
       {{-2400, 50, 1600}, 5000, {1, 0, 0}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}},
       1,
       1,
       1,
       kPorch},
      {"the cave, away from its window",
       {{-2400, 50, 1600}, 5000, {-1, 0, 0}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}},
       half,
       1,
       half,
       kCave},
      // Half a cell before the wall of cells at 16 m, looking on: one of the two at random.
      {"at the porch's end",
       {{1550, 50, 50}, 5000, {1, 0, 0}, 0, {4800, 50, 50}, kHalf, {0, 0, 1}},
       (1 + between) / 2,
       (1 + sun_between) / 2,
       (1 + between) / 2,
       kPorchsEnd},
      {"the room, its window too dim",
       {{-800, 50, 50}, 50, {0, 1, 0}, 0, {4800, 50, 50}, 3, {0, 0, 1}},
       lifted(in_room, 1, 3, in_open),
       1,
       lifted(in_room, 1, 3, stops(kGround)),
       kRoom},
      {"the room, hardly a window",
       {{-800, 50, 50}, 5, {0, 1, 0}, 0, {4800, 50, 50}, 0.01f, {0, 0, 1}},
       32,
       1,
       32,
       kRoom},
      {"the room, enough of a window",
       {{-800, 50, 50}, 50, {0, 1, 0}, 0, {4800, 50, 50}, 70, {0, 0, 1}},
       1,
       1,
       1,
       kRoom},
      {"the room, lamps in it",
       {{-800, 50, 50}, 50, {0, 1, 0}, 0, {4800, 50, 50}, 3, {0, 0, 1}, 1, 40},
       lifted(in_room, 1, 3, in_open, 40),
       1,
       lifted(in_room, 1, 3, stops(kGround), 40),
       kRoom},
      {"the room, enough of lamps",
       {{-800, 50, 50}, 50, {0, 1, 0}, 0, {4800, 50, 50}, 3, {0, 0, 1}, 1, 90},
       1,
       1,
       1,
       kRoom},
      {"the room, the day off its own wall",
       {{-800, 50, 50}, 50, {0, 1, 0}, 0, {-1200, 50, 50}, 3, {0, 0, 1}},
       lifted(in_room, 1, 3, in_open),
       1,
       1,
       kRoom},
      {"the room, a lamp's light from outside",
       {{-800, 50, 50}, 50, {0, 1, 0}, 0, {4800, 50, 50}, 3, {0, 0, 1}, 0},
       lifted(in_room, 1, 3, in_open),
       1,
       1,
       kRoom},
      {"the room, from the place between",
       {{-800, 50, 50}, 50, {0, 1, 0}, 0, {800, 50, 50}, 3, {0, 0, 1}},
       lifted(in_room, 1, 3, in_open),
       1,
       lifted(in_room, 1, 3, in_between),
       kRoom},
      {"the room, a mirror of its window",
       {{-800, 50, 50}, 50, {0, 1, 0}, 1, {4800, 50, 50}, 3, {0, 0, 1}},
       1,
       1,
       1,
       kRoom,
       kBounced * (50 * (1 - kUnder) + kRoom * kUnder)},
      {"between, too dim",
       {{800, 50, 50}, 50, {0, 0, 1}, 0, {4800, 50, 50}, 40, {0, 0, 1}},
       lifted(in_between, shut_between, 40, in_open),
       1,
       lifted(in_between, shut_between, 40, stops(kGround)),
       kBetween},
      {"the porch, too dim", {{2400, 50, 50}, 50, {0, 0, 1}, 0, {4800, 50, 50}, 3, {0, 0, 1}}, 1, 1, 1, kPorch},
      // What a mirror shows of a surface's light is what the eye sees there: a share of it the bake's.
      {"the porch, a mirror of the cave",
       {{2400, 50, 50}, 3, {0, 1, 0}, 1, {-2400, 50, 50}, kHalf, {0, 0, 1}},
       1,
       1,
       1,
       kPorch,
       kBounced * (3 * (1 - kUnder) + kCave * kUnder)},
      {"the porch, half a mirror of the cave",
       {{2400, 50, 50}, 3, {0, 1, 0}, 0.5f, {-2400, 50, 50}, kHalf, {0, 0, 1}},
       1,
       1,
       1,
       kPorch,
       std::sqrt(kBounced) * (3 * (1 - kUnder / 2) + kCave * kUnder / 2)},
      {"the porch, a mirror of a character in the cave, dimmed",
       {{2400, 50, 50}, 3, {0, 1, 0}, 1, {-2400, 50, 50}, kHalf, {0, 0, 1}, 1, 0, 1},
       1,
       1,
       1,
       kPorch,
       kBounced * (3 * (1 - kUnder) + kCave * kLeft * kUnder)},
      {"the porch, no mirror of one",
       {{2400, 50, 50}, 3, {0, 1, 0}, 0, {-2400, 50, 50}, kHalf, {0, 0, 1}, 1, 0, 1},
       1,
       1,
       1,
       kPorch},
      {"the porch, a mirror of a place with no bake",
       {{2400, 50, 50}, 3, {0, 1, 0}, 1, {-4800, 50, 50}, kHalf, {0, 0, 1}},
       1,
       1,
       1,
       kPorch,
       kBounced * 3,
       1,
       3},
      // Of a brighter place a mirror shows no more of the bake's light than there is round itself.
      {"the cave, a mirror of the ground outside, dark in our scene",
       {{-2400, 50, 50}, 3, {0, 1, 0}, 1, {4800, 50, 50}, kHalf, {0, 0, 1}, 0},
       kCap * kCave / 3,
       1,
       1,
       kCave,
       kBounced * (2 + kCave * kUnder),
       0,
       2 + kCave * kUnder},
      {"the porch, a mirror of a character in the open, dimmed",
       {{2400, 50, 50}, 3, {0, 1, 0}, 1, {4800, 50, 50}, kHalf, {0, 0, 1}, 1, 0, 1},
       1,
       1,
       1,
       kPorch,
       kBounced * (2 + kPorch * kLeft * kUnder),
       2 / (2 + kPorch * kLeft * kUnder),
       2 + kPorch * kLeft * kUnder},
      {"no bake, a mirror of the ground outside",
       {{-4800, 50, 50}, 3, {0, 1, 0}, 1, {4800, 50, 50}, kHalf, {0, 0, 1}, 0},
       1,
       1,
       1,
       0,
       kBounced * (2 + kGround * kUnder),
       0,
       2 + kGround * kUnder},
      {"the cave, a mirror of the cave by a lamp",
       {{-2400, 50, 50}, 3, {0, 1, 0}, 1, {-1800, 50, 50}, kHalf, {0, 0, 1}, 0},
       kCap * kCave / 3,
       1,
       1,
       kCave,
       kBounced * (2 + kCave * kUnder),
       0,
       2 + kCave * kUnder},
  };
  // (The sun stands in +y.)
  const float translation[3] = {12300, -4500, 700};
  std::vector<Query> queries;
  for (const Case& c : cases) {
    Query q = c.query;
    for (int k = 0; k < 3; ++k) q.at[k] += translation[k], q.there[k] += translation[k];
    queries.push_back(q);
  }
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRoot(gpu.device, 2, 1, 7, "daylight by place", &error));
  ComPtr<ID3D12PipelineState> pso;
  pso.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kBakeLight, sizeof(kBakeLight), "daylight by place", &error));
  ComPtr<ID3D12Resource> asked, out;
  asked.Attach(gpu.Upload(queries));
  out.Attach(gpu.Uav(queries.size() * 32));
  if (!root || !pso || !asked || !out) {
    check(false, "daylight by place: " + error);
    return;
  }
  // `taken`: the share of the sun that the artists take off the region round the camera; `known`: the bake's grid
  // there.
  const auto ask = [&](float taken, bool known) {
    std::vector<uint8_t> level = bytes;
    const float words[4] = {0, taken, kUnder, kLeft}, none = 0;
    memcpy(level.data() + 40, words, sizeof(words));  // (sky_level.hlsli, from kSunTakenAt on)
    if (!known) memcpy(level.data() + bake_grid::kGridHeaderAt + 4, &none, 4);
    ComPtr<ID3D12Resource> grid;
    grid.Attach(UploadSky(gpu, level));
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetComputeRootSignature(root.Get());
      list->SetPipelineState(pso.Get());
      list->SetComputeRootShaderResourceView(0, grid->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(1, asked->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(2, out->GetGPUVirtualAddress());
      const float constants[7] = {0, 1, 0, kBounced, translation[0], translation[1], translation[2]};
      list->SetComputeRoot32BitConstants(3, 7, constants, 0);
      list->Dispatch(static_cast<UINT>(queries.size()), 1, 1);
    });
    auto answers = gpu.ReadArray<float>(out.Get(), queries.size() * 8);
    check(answers.size() == queries.size() * 8, "daylight by place: readback");
    answers.resize(queries.size() * 8);
    return answers;
  };
  constexpr float kTaken = 0.75f;
  const auto answers = ask(kTaken, true), whole = ask(0, true), unknown = ask(kTaken, false);
  for (size_t i = 0; i < std::size(cases); ++i) {
    const Case& c = cases[i];
    const float right[4] = {c.sky, c.sun, c.through, c.level};
    const float* const got = &answers[i * 8];
    const float shown = got[5], shown_right = c.shown < 0 ? c.query.nits : c.shown;
    // The region takes its share of the sun as far as the place is shut off from the day, by its brightest side.
    const float open = c.query.at[2] > 800     ? 1
                       : c.level == kCave      ? 0
                       : c.level == kRoom      ? 0
                       : c.level == kBetween   ? 1 - shut_between
                       : c.level == kPorchsEnd ? 1 - shut_between / 2
                                               : 1;
    const float within = 1 - kTaken * (1 - open);
    bool ok = true;
    // (A cell's level is one of 254 steps, 8% apart: half a step off, and four thousand draws.)
    for (int k = 0; k < 4; ++k) ok = ok && std::fabs(got[k] - right[k]) <= 0.06f * right[k];
    ok = ok && std::fabs(shown - shown_right) <= 0.06f * shown_right && std::fabs(got[4] - within) <= 0.02f;
    ok = ok && (c.day < 0 || std::fabs(got[6] - c.day) <= 0.01f) &&
         (c.comes < 0 || std::fabs(got[7] - c.comes) <= 0.06f * c.comes);
    ok = ok && whole[i * 8 + 4] == 1 && std::fabs(unknown[i * 8 + 4] - (1 - kTaken)) < 1e-6f;
    std::printf(
        "Daylight in %s: sky x%.4g (%.4g), sun x%.4g (%.4g), from there x%.4g (%.4g), bake %.3g nits "
        "(%.3g), the region's sun x%.3g (%.3g), %.4g nits there shown (%.4g), %.3g of it the day's, %.4g come\n",
        c.name, got[0], right[0], got[1], right[1], got[2], right[2], got[3], right[3], got[4], within, shown,
        shown_right, got[6], got[7]);
    check(ok, std::string("daylight by place in ") + c.name);
  }
}

}  // namespace ff7rt::test
