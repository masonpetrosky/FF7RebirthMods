// The lamps' light by one drawn at random against the sum over all of them (src/lamps/lamps.hlsli,
// src/lamps/lamp_grid.hlsli): what a ray's hit takes, with and without asking for the lamps' marks, and what a pixel
// takes of the light that some have beside their own (src/lamps/lamp_lift.hpp). On a wall with a sheet 1.8 m before a
// part of it: 48 lamps before the sheet and behind it, every third with such a light, some spots, one gone, their grid
// as BuildGrid makes it. The mean of thousands of draws is the sum at every point, within the noise, and over all
// points together within 1%. So it is where such a light is held to so many nits, as on people, and then no lamp brings
// more than those. SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "kLampDraws.h"
#include "lamps/lamp_lift.hpp"
#include "lamps/lamps.hpp"

namespace ff7rt::test {

// `tlas`: a wall across x, `wall` cm ahead, and the sheet before it from `sheet_from` cm to the side on.
inline void CheckLampDraws(Gpu& gpu, Checks& check, ID3D12Resource* view, D3D12_GPU_VIRTUAL_ADDRESS tlas, float wall) {
  using Microsoft::WRL::ComPtr;
  constexpr uint32_t kLamps = 50, kPoints = 96, kLanes = 64, kDraws = 128, kAnswers = 7;  // (lamp_draws.hlsl)
  constexpr uint32_t kAsked = kPoints + 6;
  const float pre[3] = {-61500, 104400, -12450};
  std::mt19937 random(5);
  const auto between = [&](float lo, float hi) {
    return lo + (hi - lo) * static_cast<float>(random() >> 8) / static_cast<float>(1u << 24);
  };
  std::vector<lamps::Lamp> lamps(kLamps);
  const lamps::LiftSettings rule;
  for (uint32_t i = 0; i < kLamps - 2; ++i) {
    lamps::Lamp& l = lamps[i];
    l = {};
    const float at[3] = {between(0, wall - 70), between(-600, 600), between(-300, 300)};
    const float hue[3] = {1, between(0.3f, 1), between(0.05f, 1)}, cd = i == 7 ? 0 : between(1, 8);
    const float lum = 0.2126f * hue[0] + 0.7152f * hue[1] + 0.0722f * hue[2];
    for (int k = 0; k < 3; ++k) l.position[k] = at[k] - pre[k], l.color[k] = hue[k] * cd * 1e4f / lum;
    l.inv_radius = 1 / between(150, 450);
    l.source_radius = i % 2 != 0 ? 5.0f : 0.0f;
    l.spot_cos = -2;
    if (i % 7 == 3) {  // a spot at the wall; `direction` leads back to the lamp
      l.direction[0] = -1;
      l.spot_cos = 0.3f, l.spot_scale = 1 / (0.8f - 0.3f);
    } else if (i % 3 == 0 && cd > 0) {
      GiveLift({between(2, 15), between(300, 800)}, rule, &l);
    }
  }
  // A broad source apart from the others. The sheet (fit_seen_test.cpp) ends at y = -125, right across
  // the middle of the source for a hit there. A shadow ray to the centre alone gives all or nothing.
  auto& broad = lamps[kLamps - 2];
  broad.position[0] = wall - 400 - pre[0];
  broad.position[1] = -125 - pre[1];
  broad.position[2] = 1900 - pre[2];
  broad.source_radius = 120;
  broad.inv_radius = 1.0f / 700;
  broad.spot_cos = -2;
  broad.extra = -1;
  for (float& c : broad.color) c = 1e6f;
  // A small, warm fixture found in the picture. The scan's 10 cm bounds must never turn into
  // a second point light between the edge of the source and the edge of those bounds.
  auto& found = lamps.back();
  found.position[0] = wall - 12 - pre[0];
  found.position[1] = -pre[1];
  found.position[2] = 3100 - pre[2];
  found.source_radius = 4.62f;
  found.inv_radius = 0.1f;
  found.spot_cos = -2;
  found.key = 1;
  for (float& c : found.color) c = 2e6f;
  GiveLift({1, 400, 45}, rule, &found);
  std::vector<uint8_t> bytes(kLamps * sizeof(lamps::Lamp));
  std::memcpy(bytes.data(), lamps.data(), bytes.size());
  lamps::GridStats grid;
  lamps::BuildGrid(lamps.data(), kLamps, &bytes, &grid);
  std::vector<float> points;
  for (uint32_t i = 0; i < kPoints; ++i)
    points.insert(points.end(), {wall, between(-450, 450), between(-250, 250), 0, -1, 0, 0, 0});
  for (float y : {-275.f, -125.f, 25.f}) points.insert(points.end(), {wall, y, 1900, 1, -1, 0, 0, 0});
  for (float d : {3.f, 6.f, 11.f}) points.insert(points.end(), {wall - 12 + d, 0, 3100, 0, -1, 0, 0, 0});

  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(
      gpu.device,
      {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 3), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 4),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 6),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 12), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 13),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1),
       compute::RootConstants(0, 0, 10)},
      "the lamps drawn at random", &error));
  ComPtr<ID3D12PipelineState> pso;
  if (root)
    pso.Attach(compute::MakePipeline(gpu.device, root.Get(), kLampDraws, sizeof(kLampDraws),
                                     "the lamps drawn at random", &error));
  ComPtr<ID3D12Resource> given, asked, none, out;
  given.Attach(gpu.Upload(bytes));
  asked.Attach(gpu.Upload(points));
  none.Attach(gpu.Upload(std::vector<uint32_t>(64)));
  const size_t floats = size_t{kAsked} * kLanes * kAnswers * 4;
  out.Attach(gpu.Uav(floats * 4));
  if (!pso || !given || !asked || !none || !out) {
    check(false, "the lamps drawn at random: " + error);
    return;
  }
  // (Four at a pixel, eight where they gleam, as path_indirect.hlsl's kAddedPicks and kGleamPicks; and so many that a
  // cell's are weighed all.)
  struct Way {
    uint32_t picks;
    float most;  // nits; 0: no limit
    float roughness;
  };
  float strongest_free = 0;
  for (const Way way : {Way{4, 0, 0.7f}, Way{64, 0, 0.5f}, Way{8, 2, 0.5f}, Way{8, 0, 0.3f}, Way{64, 2, 0.3f}}) {
    const uint32_t picks = way.picks;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetComputeRootSignature(root.Get());
      list->SetPipelineState(pso.Get());
      list->SetComputeRootShaderResourceView(0, tlas);
      for (UINT i = 1; i <= 3; ++i) list->SetComputeRootShaderResourceView(i, none->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(4, given->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(5, asked->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(6, out->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(7, view->GetGPUVirtualAddress());
      const float alpha = way.roughness * way.roughness;
      uint32_t constants[10] = {0, 0, 0, kLamps, 0, 0, 0, picks};
      std::memcpy(&constants[4], pre, sizeof(pre));
      std::memcpy(&constants[8], &way.most, sizeof(way.most));
      std::memcpy(&constants[9], &alpha, sizeof(alpha));
      list->SetComputeRoot32BitConstants(8, 10, constants, 0);
      list->Dispatch(kAsked, 1, 1);
    });
    const auto answers = gpu.ReadArray<float>(out.Get(), floats);
    if (answers.size() != floats) {
      check(false, "the lamps drawn at random: readback");
      return;
    }
    constexpr double kAll = double{kLanes} * kDraws;
    struct {
      const char* name;
      int drawn, right;  // which answers
      double sum = 0, of = 0, noise = 0;
      uint32_t off = 0, lit = 0;
    } kinds[] = {{"a hit's", 1, 0},
                 {"a hit's with the marks", 2, 0},
                 {"a pixel's beside the lamps' own", 4, 3},
                 {"its gleam", 6, 5}};
    float strongest = 0;  // what one lamp's light beside its own brings at the most, by its strongest colour
    for (uint32_t p = 0; p < kAsked; ++p) {
      strongest = std::max(strongest, answers[(size_t{p} * kLanes * kAnswers + 3) * 4 + 3]);
      double sums[kAnswers][4] = {};
      for (uint32_t lane = 0; lane < kLanes; ++lane)
        for (uint32_t a = 0; a < kAnswers; ++a)
          for (int k = 0; k < 4; ++k) sums[a][k] += answers[((size_t{p} * kLanes + lane) * kAnswers + a) * 4 + k];
      if (p >= kPoints + 3) {
        const double d = points[p * 8] - (wall - 12), x = d * d / (400 * 400), window = 1 - x * x;
        const double soft = 2e6 * window * window / ((d * d + 45 * 45) * 3.14159265);
        for (int a : {0, 1, 2})
          check(std::fabs(sums[a][0] / (a == 0 ? kLanes : kAll) / soft - 1) < 0.001,
                "a found fixture must give soft light alone across its source boundary");
        continue;
      }
      if (p >= kPoints) {
        const float y = points[p * 8 + 1] + 125;
        const double d2 = 400 * 400 + y * y, x = d2 / (700 * 700), window = 1 - x * x;
        const double full = 1e6 * window * window * (400 / std::sqrt(d2)) / (d2 * 3.14159265);
        const double seen = sums[1][0] / (kAll * full);
        check(std::fabs(seen - (y < 0 ? 1 : y == 0 ? 0.5 : 0)) < 0.02, "bounced light across a wide source");
        if (y == 0 && picks == 4) std::printf("  broad source half covered, %.1f%% seen\n", 100 * seen);
        continue;
      }
      for (auto& kind : kinds) {
        const double of = kind.right == 0 ? kLanes : kAll;  // (the sum over all lamps is one a lane)
        const double weights[3] = {0.2126, 0.7152, 0.0722};
        double got = 0, right = 0;
        for (int k = 0; k < 3; ++k)
          got += weights[k] * sums[kind.drawn][k] / kAll, right += weights[k] * sums[kind.right][k] / of;
        const double spread = std::sqrt(std::max(sums[kind.drawn][3] / kAll - got * got, 0.0));
        kind.sum += got, kind.of += right;
        if (right > 0) ++kind.lit, kind.noise += spread / right;
        // (Each colour, not the brightness alone.)
        bool ok = true;
        for (int k = 0; k < 3; ++k) {
          const double mine = sums[kind.drawn][k] / kAll, its = sums[kind.right][k] / of;
          ok = ok && std::fabs(mine - its) <= 5 * spread * (its + 1e-9) / (right + 1e-9) / std::sqrt(kAll) + 0.01 * its;
        }
        kind.off += !ok;
      }
    }
    for (const auto& kind : kinds) {
      std::printf(
          "Lamps by one at random, %u weighed at a pixel, held to %.0f nits, roughness %.1f, %s: x%.4f of the sum over "
          "all, %u of %u points off, one draw spreads by %.2f of its light\n",
          picks, way.most, way.roughness, kind.name, kind.sum / kind.of, kind.off, kind.lit,
          kind.noise / std::max(kind.lit, 1u));
      check(kind.lit > kPoints / 2 && kind.off == 0 && std::fabs(kind.sum / kind.of - 1) < 0.01,
            std::string("the lamps' light by one at random is not that of them all: ") + kind.name);
    }
    if (way.most == 0) strongest_free = std::max(strongest_free, strongest);
    std::printf("  one lamp's light beside its own brings %.2f nits at the most (held to %.0f)\n", strongest, way.most);
    check(way.most == 0 || (strongest <= way.most && strongest > 0.8f * way.most && strongest_free > 2 * way.most),
          "a lamp's light beside its own is not held to what a person may have of it");
  }
  std::printf("  (%u lamps, cells of %.0f cm, at most %u of their own light and %u of another in one)\n", kLamps,
              grid.cell, grid.most_own, grid.most_lifted);
}

}  // namespace ff7rt::test
