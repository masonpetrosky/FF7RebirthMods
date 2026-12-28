// What a surface shows of the bounced light (src/fill_light.hlsli): ours, whole, and where the game has a bake as much
// of the artists' over it as the room lacks; where a shot leaves less of their ambient light on what is marked for it,
// the whole least of that, whatever the room lacks (the composite lays under ours only what is missing:
// composite_test.cpp, 3d). Their part goes by how open the surface is, the whole by the player's lift. Our part is the
// light written, theirs what the mark over it asks for (src/fill_mark.h): on each pixel the step under it or over it,
// and among neighbours just as much as it is. And what a room lacks: what its own light falls short of the least it
// should have. SPDX-License-Identifier: MIT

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
#include "fill_mark.h"
#include "gpu.hpp"
#include "kShownLight.h"
#include "sky_buffer.hpp"
#include "textures.hpp"

namespace ff7rt::test {

inline void CheckShownLight(Gpu& gpu, Checks& check) {
  using Microsoft::WRL::ComPtr;
  struct Case {
    float bake[4], ours[3], material, open, level, roughness, distance, lacks;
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
    c.lacks = i % 7 == 0 ? 0.0f : i % 7 == 1 ? 1.0f : draw(0, 1);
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
  size_t wrong = 0, strange = 0, numbers = 0, mistold = 0, told = 0, unmeasured = 0;
  double beside = 0;  // the marks' own light against the right one, in log2, all of them together
  for (const auto& [share, left] : {std::pair{0.0f, 1.0f}, std::pair{1.0f / 3, 0.05f}, std::pair{1.0f, 0.5f}}) {
    std::vector<float> words(32, 0.0f);
    words[12] = share, words[13] = left;  // (sky_level.hlsli, kFillAt and kFillDimAt)
    ComPtr<ID3D12Resource> level;
    level.Attach(UploadSky(gpu, words));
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
      const bool dimmed = i % 3 == 0 && left < 1;
      const double by = c.bake[3] == 1 ? share * (dimmed ? left : c.lacks) : 0;
      const double lit = c.open;
      for (int k = 0; k < 3; ++k) {
        const double right = std::min(double{c.ours[k]} * c.level, 60000.0);
        strange += !std::isfinite(got[k]) || got[k] < 0 || got[k] > 60000;
        wrong += std::fabs(got[k] - right) > 1e-4 * right + 1e-6 * (1 + c.ours[k] * c.level);
      }
      // The mark: a half float to the bit, which says how bright the artists' part is, to a step of its own (a 24th of
      // a stop), and how large a part of the bake's light, to half a step (an 8th).
      const uint16_t bits = FloatToHalf(got[3]);
      const fill_mark::Mark mark = fill_mark::ReadMark(bits);
      double theirs = 0;
      constexpr double kLuminance[] = {0.2126, 0.7152, 0.0722};
      for (int k = 0; k < 3; ++k) theirs += kLuminance[k] * (std::isnan(c.bake[k]) ? 0 : std::max(c.bake[k], 0.0f));
      const double part = by * lit * c.level, light = theirs * part;
      wrong += !mark.ours || HalfToFloat(bits) != got[3];
      const auto apart = [](double x, double y) { return std::fabs(std::log2(x / y)); };
      // (The lowest step of both together is no mark: 2^-14, a hundredth of what a pixel can show.)
      if (light < 6.3e-5) mistold += mark.light > 7e-5;
      else if (light < 60) {
        mistold += apart(mark.light, light) > 0.043 || (part > 0.0065 && part < 1.4 && apart(mark.part, part) > 0.127);
        if (light > 1e-4 && mark.light > 0) beside += std::log2(mark.light / light), ++told;
      }
      numbers += got[6] != 1;
      const double t = std::clamp((c.roughness - 0.10) / 0.52, 0.0, 1.0);
      wrong += std::fabs(got[4] - t * t * (3 - 2 * t)) > 1e-4;
      wrong += std::fabs(got[5] - (c.distance < 0 ? 1.0 : std::min(c.distance / 100.0, 1.0))) > 1e-5;
      const double least = share * c.level;
      unmeasured += std::fabs(got[7] - (least > 0 ? std::clamp(1 - c.open / least, 0.0, 1.0) : 0.0)) > 1e-4;
    }
  }
  beside /= static_cast<double>(std::max<size_t>(told, 1));
  std::printf(
      "The light shown: %zu cases, %zu wrong, %zu no light at all, %zu marks that ask for another part; the mean of "
      "%zu "
      "beside the right one by %+.2f%%\n",
      3 * kCases, wrong, strange, mistold, told, 100 * (std::exp2(beside) - 1));
  check(mistold == 0, "the mark over a surface's light does not ask for the artists' share of it");
  check(told > kCases && std::fabs(beside) < 0.001, "the marks together ask for more or less than the artists' share");
  check(wrong == 0 && strange == 0, "a surface shows another light than ours and the artists' part of theirs");
  check(unmeasured == 0, "a room lacks something else than its own light falls short of the least by");
  check(numbers == 0, "the rays' numbers are not the sequence's");
}

}  // namespace ff7rt::test
