// The sky a picture shows, by the pass that reads it off Ray Reconstruction's inputs (src/atmosphere/shown_sky.cpp):
// the mean of what lies behind everything, at its stops, over the exposure it was drawn with, and nothing of a picture
// without one. And the sky our rays find (src/atmosphere/sky.hpp): by the sun where there is one, else that one, and
// none from another place. SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "atmosphere/shown_sky.hpp"
#include "atmosphere/sky.hpp"
#include "atmosphere/sky_shape.h"
#include "gpu.hpp"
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
    int points = 0, of_part[kSkyParts] = {};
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
        ++of_part[SkyPartOf(static_cast<float>(way[0]), static_cast<float>(way[1]), high)];
      }
    const ShownSky got = look(open, 20);
    std::printf("A part of a clear sky %.3f of its mean, over %u points (%.3f, %d)\n", got.clear, got.points,
                std::exp2(clear / points), points);
    check(static_cast<int>(got.points) == points && std::fabs(got.clear / std::exp2(clear / points) - 1) < 0.01,
          "a part of a clear sky");
    int seen_parts = 0;
    for (int i = 0; i < kSkyParts; ++i) {
      check(std::abs(static_cast<int>(got.parts[i].points) - of_part[i]) <= 1, "the parts of the sky");
      if (got.parts[i].points > 0) ++seen_parts;
    }
    check(seen_parts >= 4, "too few parts of the sky");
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

  // A sun of a real one's strength has a real sky: at 30 degrees some 15,300 lux from it, blue, and by a sun a
  // thousandth as strong a thousandth of that. Near the horizon it is neither none nor without end.
  const float up[3] = {0.8660254f, 0, 0.5f}, low[3] = {1, 0, 0.001f};
  float lux[3], sky[3], dim[3];
  for (float& c : lux) c = 133100 * std::exp(-0.42f);
  SkyUnderSun(lux, up, sky);
  for (float& c : lux) c *= 0.001f;
  SkyUnderSun(lux, up, dim);
  std::printf("The sky under a sun at 30 degrees: %.0f %.0f %.0f nits\n", sky[0], sky[1], sky[2]);
  check(std::fabs(LuminanceOf(sky) * 3.14159265f / 15288 - 1) < 0.01f && sky[2] > 1.2f * sky[0], "the sky under a sun");
  check(std::fabs(LuminanceOf(dim) / LuminanceOf(sky) - 0.001f) < 1e-5f, "a weaker sun's sky");
  SkyUnderSun(lux, low, dim);
  check(std::isfinite(LuminanceOf(dim)) && LuminanceOf(dim) > 0 && LuminanceOf(dim) < LuminanceOf(sky),
        "the sky under a sun at the horizon");

  // On open level ground the light in the shade is what it is under a real sky with few clouds: a fifth to two fifths
  // of that in the sun. How it lies adds nothing to it and takes nothing away; a wall that faces away from the sun gets
  // less of it, one across it as much, and the ground beyond sends back a fifth.
  for (const float degrees : {15.0f, 30.0f, 40.0f, 60.0f}) {
    const float height = std::sin(degrees / 57.29578f), way[3] = {std::cos(degrees / 57.29578f), 0, height};
    for (float& c : lux) c = 0.7f * 133100 * std::exp(-0.21f / height);
    SkyUnderSun(lux, way, sky);
    const float shade = LuminanceOf(sky) * 3.14159265f, lit = shade + lux[1] * height;
    const float clear_lux = 0.7f * (800 + 15500 * std::sqrt(height));
    check(shade >= clear_lux && shade <= 1.5f * clear_lux, "the open shade's light");
    const SkySpread lies = SpreadOf(lux, way, LuminanceOf(sky), 0, ClearSkyBehind(height));
    const float mean = ClearSkyMean(height);
    double sums[4] = {}, whole[4] = {}, real = 0;
    constexpr int kUp = 200, kRound = 360;
    for (int i = 0; i < kUp; ++i) {
      const float up_to = (static_cast<float>(i) + 0.5f) / kUp, out = std::sqrt(1 - up_to * up_to);
      for (int j = 0; j < kRound; ++j) {
        const float turn = (static_cast<float>(j) + 0.5f) * 2 * 3.14159265f / kRound;
        const float d[3] = {out * std::cos(turn), out * std::sin(turn), up_to};
        const float light = 1 + d[0] * lies.lean[0] + d[1] * lies.lean[1];
        const float a_real = 1 + (ClearSkyAt(d[2], d[0] * way[0] + d[2] * way[2]) / mean - 1) / kFewClouds;
        check(light > 0.4f && light < 1.6f, "a sky's brightest and darkest");
        if (d[0] < 0) real -= a_real * d[0];
        const float faces[4] = {d[2], -d[0], d[1], d[0]};  // level, away from the sun, across it, toward it
        for (int k = 0; k < 4; ++k)
          if (faces[k] > 0) sums[k] += light * faces[k], whole[k] += faces[k];
      }
    }
    std::printf(
        "Daylight at %.0f degrees: shade %.2f of sun; walls away %.2f (%.2f), across %.2f, toward %.2f; ground %.2f\n",
        degrees, shade / lit, sums[1] / whole[1], real / whole[1], sums[2] / whole[2], sums[3] / whole[3], lies.ground);
    check(std::fabs(sums[0] / whole[0] - 1) < 0.02, "how a sky lies changes its light");
    check(std::fabs(sums[1] / real - 1) < 0.03, "a wall that faces away from the sun");
    check(std::fabs(lies.ground * shade / lit - 0.2f) < 0.001f, "the ground beyond");
  }
  const SkySpread grey_day = SpreadOf(lux, up, 1000, 1, 1), no_sky = SpreadOf(dim, up, 0, 0, 1);
  check(grey_day.lean[0] == 0 && grey_day.lean[1] == 0, "clouds lean as a clear sky does");
  check(std::isfinite(no_sky.ground), "a sky that is not there");

  // Day, a room by night whose sky has not been seen, that sky seen, a load to another night.
  Sky rule;
  // A look whose sky lies in one part of it, `side`.
  int side = 0;
  const auto step = [&side](Sky& sky, const float* sun, const float* way, const Arrival& arrival, float seconds,
                            ShownSky shown, float* found, bool clouds = true) {
    for (int c = 0; c < 3; ++c) shown.parts[side].stops[c] = std::log2(std::max(shown.rgb[c], 1e-6f));
    shown.parts[side].points = shown.points;
    return sky.Step(sun, way, arrival, seconds, shown, found, clouds);
  };
  Arrival stays, comes;
  comes.way = Arrival::Way::kLoad;
  const float no_sun[3] = {};
  ShownSky night;
  float rgb[3];
  for (float& c : lux) c = 70000;
  check(step(rule, lux, up, stays, 0.02f, night, rgb) == Sky::By::kSun && rgb[1] > 1000, "a day's sky");
  check(step(rule, no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kNothing && rgb[1] == 0,
        "a night has the day's sky");
  night = {{0.1f, 0.2f, 0.4f}, 20, 100};
  check(step(rule, no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kPicture && std::fabs(rgb[1] - 0.2f) < 1e-4f,
        "the night's sky as the picture shows it");
  night = {{0.4f, 0.8f, 1.6f}, 21, 100};
  step(rule, no_sun, up, stays, 0.02f, night, rgb);
  check(rgb[1] > 0.2f && rgb[1] < 0.21f, "a flash of the sky lights everything at once");
  check(step(rule, no_sun, up, comes, 0.02f, night, rgb) == Sky::By::kNothing && rgb[1] == 0, "another place's sky");
  night.look = 25;
  check(step(rule, no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kNothing, "a look from before the load");
  night.look = 40;
  check(step(rule, no_sun, up, stays, 0.02f, night, rgb) == Sky::By::kPicture && rgb[1] > 0.79f, "the new place's sky");

  // A sun at a fifth of its strength behind clouds: the sky that the picture shows, never more than a cloudy sky under
  // the whole sun, and the sun's own where the picture shows that part of a clear one or a darker. No step between the
  // two, a turn of the camera moves it by little, and one toward the sun does not clear it.
  Sky day;
  for (float& c : lux) c = 0.2f * 133100 * std::exp(-0.42f);
  ShownSky grey = {{4500, 4500, 4500}, 0, 100, 0.75f};
  step(day, lux, up, stays, 0.02f, grey, rgb);
  const float clear = LuminanceOf(rgb);
  grey.look = 20;
  check(step(day, lux, up, stays, 0.02f, grey, rgb) == Sky::By::kClouds && std::fabs(LuminanceOf(rgb) - 4500) < 1 &&
            std::fabs(rgb[2] - rgb[0]) < 1,
        "the clouds before the sun");
  check(clear > 900 && clear < 1100 && day.spread().lean[0] == 0, "a veiled sun's own sky");
  const float before = LuminanceOf(rgb);
  for (float& c : grey.rgb) c = 9000;
  step(day, lux, up, stays, 0.02f, grey, rgb);
  check(LuminanceOf(rgb) > before && LuminanceOf(rgb) < 1.003f * before, "a turn of the camera moves the sky's light");
  check(step(day, lux, up, stays, 0.02f, grey, rgb, false) == Sky::By::kSun && LuminanceOf(rgb) == clear, "without it");
  for (float& c : grey.rgb) c = 4500;
  grey.clear = 4500 / clear;
  check(step(day, lux, up, stays, 1000, grey, rgb) == Sky::By::kClouds && std::fabs(LuminanceOf(rgb) - 4500) < 1,
        "clouds seen, then the way to the sun");
  Sky bright;
  step(bright, lux, up, stays, 0.02f, ShownSky{}, rgb);
  check(step(bright, lux, up, stays, 0.02f, grey, rgb) == Sky::By::kSun && LuminanceOf(rgb) == clear,
        "a clear sky by its sun");
  for (float& c : grey.rgb) c = 1e6f;
  step(day, lux, up, stays, 1000, grey, rgb);
  check(std::fabs(LuminanceOf(rgb) / BrightestSky(up) - 1) < 0.001f, "a sky brighter than any");
  for (float& c : grey.rgb) c = 100;
  check(step(day, lux, up, stays, 1000, grey, rgb) == Sky::By::kSun && LuminanceOf(rgb) == clear, "a darker one shown");
  grey.clear = 0.75f;
  for (float& c : grey.rgb) c = 0.75f * std::exp2(0.801f) * BrightestSky(up) * OfARealSun(lux, up);
  const float below[3] = {0.73f, 0, -0.68f};
  Sky cave;
  check(cave.Step(lux, below, stays, 0.02f, ShownSky{}, rgb) == Sky::By::kNothing && LuminanceOf(rgb) == 0 &&
            cave.spread().lean[0] == 0,
        "a light from below the ground");
  Sky some;
  step(some, lux, up, stays, 0.02f, ShownSky{}, rgb);
  check(step(some, lux, up, stays, 0.02f, grey, rgb) == Sky::By::kClouds, "a few clouds");
  float own[3];
  SkyUnderSun(lux, up, own);
  for (int c = 0; c < 3; ++c) check(std::fabs(rgb[c] / own[c] - 1) < 0.003f, "a step from the one sky to the other");

  // By night one looks to and fro between two sides of a sky, the one twice as bright: once both are known the light
  // stays as it is, between the two; and what one looks at does change it when it changes itself.
  Sky turned;
  float least = 1e9f, most = 0;
  for (int i = 0; i < 6000; ++i) {
    side = i / 300 % 2;
    const float light = side == 0 ? 0.2f : 0.4f;
    step(turned, no_sun, up, stays, 0.02f, {{light, light, light}, static_cast<uint64_t>(20 + i), 100}, rgb);
    if (i == 5) check(std::fabs(rgb[1] - 0.2f) < 1e-3f, "the first look counts at once");
    if (i >= 3000) least = std::min(least, rgb[1]), most = std::max(most, rgb[1]);
  }
  std::printf("A sky of 0.2 and 0.4 nits looked at by turns: %.4f to %.4f\n", least, most);
  check(most / least < 1.02f && least > 0.27f && most < 0.29f, "the light turns with the camera");
  for (int i = 0; i < 500; ++i) {
    side = i / 25 % 2;
    step(turned, no_sun, up, stays, 0.02f, {{0.1f, 0.1f, 0.1f}, static_cast<uint64_t>(6020 + i), 100}, rgb);
  }
  check(rgb[1] < 0.12f, "a sky that grows dark");
}

}  // namespace ff7rt::test
