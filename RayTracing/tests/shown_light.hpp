// What a surface shows of the bounced light (src/fill_light.hlsli): the plain mean of ours and the artists', by the
// share the sky's level says, wherever the game has a bake, and ours alone elsewhere. The artists' part goes by how
// open the surface is and by what the shot leaves of their ambient light where the surface is marked for it; the whole
// by the player's lift. SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "compute.hpp"
#include "gpu.hpp"
#include "kShownLight.h"

namespace ff7rt::test {

inline void CheckShownLight(Gpu& gpu, Checks& check) {
  using Microsoft::WRL::ComPtr;
  struct Case {
    float bake[4], ours[3], material, open, level, roughness, distance;
  };
  constexpr size_t kCases = 4096;
  std::mt19937 random(20261224);
  const auto draw = [&](float from, float to) { return std::uniform_real_distribution<float>(from, to)(random); };
  std::vector<Case> cases(kCases);
  for (size_t i = 0; i < kCases; ++i) {
    Case& c = cases[i];
    const float exposure = std::exp2(draw(-8, 8));
    for (int k = 0; k < 3; ++k) c.bake[k] = draw(0, 2) * exposure, c.ours[k] = draw(0, 2) * exposure;
    c.bake[3] = i % 8 == 0 ? 0.0f : i % 8 == 1 ? 2.0f : 1.0f;  // (no bake there; our own light of the frame before)
    c.material = static_cast<float>((i % 3 == 0 ? 16 : i % 3 == 1 ? 32 : 0) | (1 + i % 9)) / 255;
    c.open = draw(0, 1);
    c.level = i % 5 == 0 ? 1.0f : draw(0.5f, 4);
    c.roughness = static_cast<float>(i) / (kCases - 1);
    c.distance = i % 4 == 0 ? -1.0f : draw(0, 250);
  }
  cases[2].bake[0] = -3;  // (what no bake should hold)
  cases[3].bake[1] = std::numeric_limits<float>::quiet_NaN();
  cases[4].ours[2] = 5e7f;
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRoot(gpu.device, 2, 1, 0, "the light shown", &error));
  ComPtr<ID3D12PipelineState> pso;
  pso.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kShownLight, sizeof(kShownLight), "the light shown", &error));
  ComPtr<ID3D12Resource> asked, out;
  asked.Attach(gpu.Upload(cases));
  out.Attach(gpu.Uav(kCases * 32));
  if (!root || !pso || !asked || !out) {
    check(false, "the light shown: " + error);
    return;
  }
  size_t wrong = 0, strange = 0, numbers = 0;
  for (const auto& [share, left] : {std::pair{0.0f, 1.0f}, std::pair{1.0f / 3, 0.05f}, std::pair{1.0f, 0.5f}}) {
    std::vector<float> words(32, 0.0f);
    words[12] = share, words[13] = left;  // (sky_level.hlsli, kFillAt and kFillDimAt)
    ComPtr<ID3D12Resource> level;
    level.Attach(gpu.Upload(words));
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetComputeRootSignature(root.Get());
      list->SetPipelineState(pso.Get());
      list->SetComputeRootShaderResourceView(0, level->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(1, asked->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(2, out->GetGPUVirtualAddress());
      list->Dispatch(static_cast<UINT>(kCases / 64), 1, 1);
    });
    const auto answers = gpu.ReadArray<float>(out.Get(), kCases * 8);
    if (answers.size() != kCases * 8) {
      check(false, "the light shown: readback");
      return;
    }
    for (size_t i = 0; i < kCases; ++i) {
      const Case& c = cases[i];
      const float* const got = &answers[i * 8];
      const double by = c.bake[3] == 1 ? share : 0;
      const double lit = c.open * (i % 3 == 0 ? left : 1.0f);
      for (int k = 0; k < 3; ++k) {
        const double artists = std::isnan(c.bake[k]) ? 0 : std::max(c.bake[k], 0.0f) * lit;
        const double right = std::min((c.ours[k] * (1 - by) + artists * by) * c.level, 60000.0);
        strange += !std::isfinite(got[k]) || got[k] < 0 || got[k] > 60000;
        wrong += std::fabs(got[k] - right) > 1e-4 * right + 1e-6 * (1 + c.ours[k] * c.level);
      }
      wrong += got[3] != 2;  // (the composite's marker of ours)
      numbers += got[6] != 1;
      const double t = std::clamp((c.roughness - 0.10) / 0.52, 0.0, 1.0);
      wrong += std::fabs(got[4] - t * t * (3 - 2 * t)) > 1e-4;
      wrong += std::fabs(got[5] - (c.distance < 0 ? 1.0 : std::min(c.distance / 100.0, 1.0))) > 1e-5;
    }
  }
  std::printf("The light shown: %zu cases, %zu wrong, %zu no light at all\n", 3 * kCases, wrong, strange);
  check(wrong == 0 && strange == 0, "a surface shows another light than the mean of the two");
  check(numbers == 0, "the rays' numbers are not the sequence's");
}

}  // namespace ff7rt::test
