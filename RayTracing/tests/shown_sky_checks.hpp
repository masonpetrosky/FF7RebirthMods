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
#include "sky_shape.h"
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

  // The same half as bright a sky seen upward with the sun at 45 degrees behind the camera and before it: its part of a
  // clear sky is less than the whole's mean away from the sun, more toward it, by the numbers of the sky's own shape.
  const auto part = [&](float side) {
    // A camera that looks 30 degrees up along x, 90 degrees across: right = -y, up = (-0.5, 0, 0.866).
    const float tall = static_cast<float>(kWidth) / kHeight;
    const float clip[16] = {0, -0.5f * tall, 0, 0.8660254f, -1, 0, 0, 0, 0, 0.8660254f * tall, 0, 0.5f, 0, 0, 0, 0};
    const float sun[3] = {side * 0.70710678f, 0, 0.70710678f};
    shown_sky::SetView(clip, sun);
    double clear = 0;
    int points = 0;
    for (int y = 0; y < 40; ++y)
      for (int x = 0; x < 64; ++x) {
        const int px = static_cast<int>((x + 0.5) * kWidth / 64), py = static_cast<int>((y + 0.5) * kHeight / 40);
        if (py >= 60) continue;
        const double sx = (px + 0.5) / kWidth * 2 - 1, sy = (1 - (py + 0.5) / kHeight * 2) / tall;
        const double way[3] = {0.8660254 - 0.5 * sy, -sx, 0.5 + 0.8660254 * sy};
        const double length = std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
        const float by_sun = static_cast<float>((way[0] * sun[0] + way[2] * sun[2]) / length);
        const float high = static_cast<float>(way[2] / length);
        if (by_sun > 0.985f) continue;
        clear += std::log2(ClearSkyAt(high, by_sun) / ClearSkyMean(sun[2]));
        ++points;
      }
    const ShownSky got = look(open, 20);
    std::printf("A part of a clear sky %.3f of its mean, over %u points (%.3f, %d)\n", got.clear, got.points,
                std::exp2(clear / points), points);
    check(static_cast<int>(got.points) == points && std::fabs(got.clear / std::exp2(clear / points) - 1) < 0.01,
          "a part of a clear sky");
    return got.clear;
  };
  const float away = part(-1), toward = part(1);
  check(away < 0.8f && toward > 1.5f, "toward the sun and away from it");
  shown_sky::SetView(nullptr, std::vector<float>(3).data());
  const ShownSky unknown = look(open, 20);
  check(unknown.clear > 0.99f && unknown.clear < 1.01f, "a view that is not known");
  shown_sky::Shutdown();
  // The mean of the shapes: a sky's light on level ground over pi.
  check(std::fabs(ClearSkyMean(0.5f) / ClearSkyMean(0.5005f) - 1) < 0.01f && ClearSkyMean(0.5f) > 0.2f, "a mean");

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
  night = {{0.1f, 0.2f, 0.4f}, 20, 100};
  check(rule.Step(no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kPicture && std::fabs(rgb[1] - 0.2f) < 1e-4f,
        "the night's sky as the picture shows it");
  night = {{0.4f, 0.8f, 1.6f}, 21, 100};
  rule.Step(no_sun, up, stays, 0.02f, night, rgb);
  check(rgb[1] > 0.2f && rgb[1] < 0.21f, "a flash of the sky lights everything at once");
  check(rule.Step(no_sun, up, comes, 0.02f, night, rgb) == Sky::By::kNothing && rgb[1] == 0, "another place's sky");
  night.look = 25;
  check(rule.Step(no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kNothing, "a look from before the load");
  night.look = 40;
  check(rule.Step(no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kPicture && rgb[1] > 0.79f, "the new place's sky");

  // A sun at a fifth of its strength behind clouds: the sky that the picture shows, never more than a cloudy sky under
  // the whole sun, and the sun's own where the picture shows that part of a clear one or a darker. No step between the
  // two, a turn of the camera moves it by little, and one toward the sun does not clear it.
  Sky day;
  for (float& c : lux) c = 0.2f * 133100 * std::exp(-0.42f);
  ShownSky grey = {{4500, 4500, 4500}, 0, 100, 0.75f};
  day.Step(lux, up, stays, 0.02f, grey, rgb);
  const float clear = LuminanceOf(rgb);
  grey.look = 20;
  check(day.Step(lux, up, stays, 0.02f, grey, rgb) == Sky::By::kClouds && std::fabs(LuminanceOf(rgb) - 4500) < 1 &&
            std::fabs(rgb[2] - rgb[0]) < 1,
        "the clouds before the sun");
  check(clear > 1000 && clear < 2000, "a veiled sun's own sky");
  const float before = LuminanceOf(rgb);
  for (float& c : grey.rgb) c = 9000;
  day.Step(lux, up, stays, 0.02f, grey, rgb);
  check(LuminanceOf(rgb) > before && LuminanceOf(rgb) < 1.003f * before, "a turn of the camera moves the sky's light");
  check(day.Step(lux, up, stays, 0.02f, grey, rgb, false) == Sky::By::kSun && LuminanceOf(rgb) == clear, "without it");
  for (float& c : grey.rgb) c = 4500;
  grey.clear = 4500 / clear;
  check(day.Step(lux, up, stays, 1000, grey, rgb) == Sky::By::kClouds && std::fabs(LuminanceOf(rgb) - 4500) < 1,
        "clouds seen, then the way to the sun");
  Sky bright;
  bright.Step(lux, up, stays, 0.02f, ShownSky{}, rgb);
  check(bright.Step(lux, up, stays, 0.02f, grey, rgb) == Sky::By::kSun && LuminanceOf(rgb) == clear,
        "a clear sky by its sun");
  for (float& c : grey.rgb) c = 1e6f;
  day.Step(lux, up, stays, 1000, grey, rgb);
  check(std::fabs(LuminanceOf(rgb) / BrightestSky(up) - 1) < 0.001f, "a sky brighter than any");
  for (float& c : grey.rgb) c = 100;
  check(day.Step(lux, up, stays, 1000, grey, rgb) == Sky::By::kSun && LuminanceOf(rgb) == clear, "a darker one shown");
  grey.clear = 0.75f;
  for (float& c : grey.rgb) c = 0.75f * std::exp2(0.801f) * clear;
  Sky some;
  some.Step(lux, up, stays, 0.02f, ShownSky{}, rgb);
  check(some.Step(lux, up, stays, 0.02f, grey, rgb) == Sky::By::kClouds, "a few clouds");
  float own[3];
  SkyUnderSun(lux, up, own);
  for (int c = 0; c < 3; ++c) check(std::fabs(rgb[c] / own[c] - 1) < 0.003f, "a step from the one sky to the other");
}

}  // namespace ff7rt::test
