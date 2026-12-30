// What a surface shows of the bounced light (src/lighting/shown_light.hlsli): ours, whole, with the player's lift; and
// the day's part of it as an eye sees it that has adjusted to the place: raised as much as that where it is dark,
// hardly where the day lies bright, never less than it is, and as much whether a ray brings it as a mirror's, as a
// rough surface's or as anything between. SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "kShownLight.h"

namespace ff7rt::test {

inline void CheckShownLight(Gpu& gpu, Checks& check) {
  using Microsoft::WRL::ComPtr;
  struct Case {
    float light[3], day, level, roughness, mirror, adjusted, lamps;
  };
  constexpr size_t kCases = 4096;
  constexpr float kFull = 0.25f;  // (kEyeFull)
  std::mt19937 random(20261224);
  const auto draw = [&](float from, float to) { return std::uniform_real_distribution<float>(from, to)(random); };
  std::vector<Case> cases(kCases);
  for (size_t i = 0; i < kCases; ++i) {
    Case& c = cases[i];
    const float nits = std::exp2(draw(-12, 14));
    for (float& channel : c.light) channel = draw(0, 2) * nits;
    c.day = i % 7 == 0 ? 0.0f : i % 7 == 1 ? 1.0f : draw(0, 1);
    c.level = i % 5 == 0 ? 1.0f : draw(0.5f, 4);
    c.roughness = static_cast<float>(i) / (kCases - 1);
    c.mirror = i % 3 == 0 ? 0.0f : i % 3 == 1 ? 1.0f : draw(0, 1);
    c.adjusted = i % 4 == 0 ? 1.0f : i % 4 == 1 ? draw(0.125f, 1) : draw(1, 8);
    c.lamps = i % 11 < 5 ? 0.0f : 1.0f;
  }
  cases[4].light[2] = 5e7f;
  std::string error;
  const std::vector<D3D12_ROOT_PARAMETER1> params = {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0),
                                                     compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0),
                                                     compute::RootConstants(0, 0, 1)};
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(gpu.device, params, "the light shown", &error));
  ComPtr<ID3D12PipelineState> pso;
  pso.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kShownLight, sizeof(kShownLight), "the light shown", &error));
  ComPtr<ID3D12Resource> asked, out;
  asked.Attach(gpu.Upload(cases));
  out.Attach(gpu.Uav(kCases * 48));
  if (!root || !pso || !asked || !out) {
    check(false, "the light shown: " + error);
    return;
  }
  size_t wrong = 0, strange = 0, numbers = 0, raised_wrong = 0, apart = 0;
  double most = 1, least_dark = 8;
  for (const float exposure : {0.0005f, 0.01f, 1.0f}) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetComputeRootSignature(root.Get());
      list->SetPipelineState(pso.Get());
      list->SetComputeRootShaderResourceView(0, asked->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
      list->SetComputeRoot32BitConstants(2, 1, &exposure, 0);
      list->Dispatch(static_cast<UINT>(kCases / 64), 1, 1);
    });
    const auto answers = gpu.ReadArray<float>(out.Get(), kCases * 12);
    if (answers.size() != kCases * 12) {
      check(false, "the light shown: readback");
      return;
    }
    for (size_t i = 0; i < kCases; ++i) {
      const Case& c = cases[i];
      const float* const got = &answers[i * 12];
      const auto near_to = [](double value, double right) { return std::fabs(value - right) <= 2e-4 * right + 1e-6; };
      // (An eye that opens raises the lamps' light as well, one that closes dims the day's alone.)
      const double share = c.day + (1 - c.day) * c.lamps, part = c.adjusted > 1 ? share : c.day;
      const double day = share * (0.2126 * c.light[0] + 0.7152 * c.light[1] + 0.0722 * c.light[2]);
      const double more = c.adjusted - 1;
      const double raise = more > 0 ? 1 + more / (1 + more * day * exposure / kFull) : c.adjusted;
      for (int k = 0; k < 3; ++k) {
        strange += !std::isfinite(got[k]) || !std::isfinite(got[8 + k]);
        wrong += !near_to(got[k], std::min(double{c.light[k]} * c.level, 60000.0));
        // (By whatever ray it comes, that part has the whole raise in the end.)
        apart += !near_to(got[8 + k], c.light[k] * (1 - part + part * raise));
      }
      wrong += got[3] != 2;
      const double t = std::clamp((c.roughness - 0.10) / 0.52, 0.0, 1.0);
      wrong += std::fabs(got[4] - t * t * (3 - 2 * t)) > 1e-4;
      numbers += got[6] != 1;
      raised_wrong +=
          !near_to(got[5], raise) || got[5] < std::min(1.0f, c.adjusted) * 0.9999f || got[5] > c.adjusted * 1.0001f;
      // (No darker place comes out brighter than a brighter one: the raised day rises with the day.)
      if (day * exposure > 1) most = std::max(most, double{got[5]});
      if (day * exposure < 1e-3 && c.adjusted > 7) least_dark = std::min(least_dark, double{got[5]} / c.adjusted);
      raised_wrong += c.mirror == 1 ? got[7] != 1 : c.mirror == 0 && !near_to(got[7], raise);
    }
  }
  std::printf(
      "The light shown: %zu cases, %zu wrong, %zu no light at all; the day raised otherwise on %zu, by a ray of "
      "another "
      "kind on %zu; at most x%.3f where it lies as bright as the white, at least %.3f of the eye's in the dark\n",
      3 * kCases, wrong, strange, raised_wrong, apart, most, least_dark);
  check(wrong == 0 && strange == 0, "a surface shows another light than ours");
  check(raised_wrong == 0 && apart == 0, "the day is raised otherwise than the eye has adjusted");
  check(most < 1.26 && least_dark > 0.95, "the eye's raise where the day is bright, or where it is dark");
  check(numbers == 0, "the rays' numbers are not the sequence's");
}

}  // namespace ff7rt::test
