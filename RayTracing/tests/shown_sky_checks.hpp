// The sky a picture shows, by the pass that reads it off Ray Reconstruction's inputs (src/shown_sky.cpp): the mean of
// what lies behind everything, at its stops, over the exposure it was drawn with, and nothing of a picture without one.
// And the sky our rays find (src/sky.hpp): by the sun where there is one, else that one, and none from another place.
// SPDX-License-Identifier: MIT

#pragma once

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "shown_sky.hpp"
#include "sky.hpp"
#include "textures.hpp"

namespace ff7rt::test {

inline void CheckShownSky(Gpu& gpu, Checks& check) {
  std::string why;
  if (!shown_sky::Initialize(gpu.device, &why)) {
    check(false, "the shown sky: " + why);
    return;
  }
  constexpr uint32_t kWidth = 320, kHeight = 180;
  constexpr float kExposure = 0.25f;
  // Above a skyline a sky of two halves two stops apart, below it a far brighter ground.
  const auto picture = [&](uint32_t skyline, ID3D12Resource** color, ID3D12Resource** depth) {
    std::vector<uint8_t> light(size_t{8} * kWidth * kHeight), z(size_t{4} * kWidth * kHeight);
    for (uint32_t y = 0; y < kHeight; ++y)
      for (uint32_t x = 0; x < kWidth; ++x) {
        const size_t at = size_t{y} * kWidth + x;
        const float sky = x < kWidth / 2 ? 1.0f : 4.0f, away = y < skyline ? 0.0f : 0.01f;
        const float rgb[4] = {0.5f, 1, 2, 1};
        for (int c = 0; c < 4; ++c) {
          const uint16_t half = FloatToHalf(rgb[c] * (y < skyline ? sky : 1000.0f) * kExposure);
          std::memcpy(&light[8 * at + 2 * c], &half, 2);
        }
        std::memcpy(&z[4 * at], &away, 4);
      }
    *color = PixelTexture(gpu, light, kWidth, kHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);
    *depth = PixelTexture(gpu, z, kWidth, kHeight, DXGI_FORMAT_R32_FLOAT);
  };
  Microsoft::WRL::ComPtr<ID3D12Resource> open[2], shut[2];
  picture(60, open[0].GetAddressOf(), open[1].GetAddressOf());
  picture(0, shut[0].GetAddressOf(), shut[1].GetAddressOf());
  const auto look = [&](Microsoft::WRL::ComPtr<ID3D12Resource>* at, int times) {
    for (int i = 0; i < times; ++i)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        shown_sky::Record(list, at[0].Get(), at[1].Get(), kWidth, kHeight, kExposure);
      });
    return shown_sky::Read();
  };
  const ShownSky none = look(shut, 20), seen = look(open, 20), gone = look(shut, 20);
  std::printf("The sky a picture shows: %.3f %.3f %.3f nits, by look %llu (%llu and %llu where it shows none)\n",
              seen.rgb[0], seen.rgb[1], seen.rgb[2], static_cast<unsigned long long>(seen.look),
              static_cast<unsigned long long>(none.look), static_cast<unsigned long long>(gone.look));
  check(none.look == 0, "a sky in a picture without one");
  for (int c = 0; c < 3; ++c)
    check(std::fabs(seen.rgb[c] / (1.0f * static_cast<float>(1 << c)) - 1) < 0.02f, "the sky a picture shows");
  check(seen.look > 0 && gone.look >= seen.look && gone.rgb[1] == seen.rgb[1], "the last sky seen is not kept");
  shown_sky::Shutdown();

  // A sun of a real one's strength has a real sky: at 30 degrees some 22,800 lux from it, blue, and by a sun a
  // thousandth as strong a thousandth of that. Near the horizon it is neither none nor without end.
  const float up[3] = {0.8660254f, 0, 0.5f}, low[3] = {1, 0, 0.001f};
  float lux[3], sky[3], dim[3];
  for (float& c : lux) c = 133100 * std::exp(-0.42f);
  SkyUnderSun(lux, up, sky);
  for (float& c : lux) c *= 0.001f;
  SkyUnderSun(lux, up, dim);
  std::printf("The sky under a sun at 30 degrees: %.0f %.0f %.0f nits\n", sky[0], sky[1], sky[2]);
  check(std::fabs(LuminanceOf(sky) * 3.14159265f / 22800 - 1) < 0.01f && sky[2] > 1.2f * sky[0], "the sky under a sun");
  check(std::fabs(LuminanceOf(dim) / LuminanceOf(sky) - 0.001f) < 1e-5f, "a weaker sun's sky");
  SkyUnderSun(lux, low, dim);
  check(std::isfinite(LuminanceOf(dim)) && LuminanceOf(dim) > 0 && LuminanceOf(dim) < LuminanceOf(sky),
        "the sky under a sun at the horizon");

  // Day, a room by night whose sky has not been seen, that sky seen, a load to another night.
  Sky rule;
  Arrival stays, comes;
  comes.way = Arrival::Way::kLoad;
  const float no_sun[3] = {};
  ShownSky night;
  float rgb[3];
  for (float& c : lux) c = 70000;
  check(rule.Step(lux, up, stays, 0.02f, night, rgb) == Sky::By::kSun && rgb[1] > 1000, "a day's sky");
  check(rule.Step(no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kNothing && rgb[1] == 0,
        "a night has the day's sky");
  night = {{0.1f, 0.2f, 0.4f}, 20};
  check(rule.Step(no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kPicture && std::fabs(rgb[1] - 0.2f) < 1e-4f,
        "the night's sky as the picture shows it");
  night = {{0.4f, 0.8f, 1.6f}, 21};
  rule.Step(no_sun, up, stays, 0.02f, night, rgb);
  check(rgb[1] > 0.2f && rgb[1] < 0.21f, "a flash of the sky lights everything at once");
  check(rule.Step(no_sun, up, comes, 0.02f, night, rgb) == Sky::By::kNothing && rgb[1] == 0, "another place's sky");
  night.look = 25;
  check(rule.Step(no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kNothing, "a look from before the load");
  night.look = 40;
  check(rule.Step(no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kPicture && rgb[1] > 0.79f, "the new place's sky");
}

}  // namespace ff7rt::test
