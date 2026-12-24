// Stage 5's sky (gi.hlsl, Calibrate and Level): one histogram per colour channel of the sky radiance the calibration
// finds (nits), in log2, kLevelBins bins each (red's, then green's, then blue's).
// SPDX-License-Identifier: MIT

static const uint kLevelBins = 256;
static const uint kRoomLevel = 0x80000000u;  // valid for rays, distinct from a fitted sky
static const uint kRoomOffset = 3 * kLevelBins;
static const uint kLocalY = 6 * kLevelBins;  // current lighting, independent of any previous sky fit
static const float kRoomScale = 16;                    // use the same log bins from 2^-12 to 4096 nits
static const float kLevelLogMin = -8;                  // log2 of the first bin's start: a dark night's 0.004 nits
static const float kLevelLogStep = 24.0 / kLevelBins;  // to 65,536 nits, about 7% a bin
static const uint kCalibrationStep = 16;               // every 16th pixel each way
static const uint kCalibrationRays = 64;               // a pixel's: Calibrate's thread group, a ray a thread
static const uint kCalibrateEvery = 8;                 // a frame calibrates every 8th row of the grid (gi.hpp's)
// In the level's buffer: the share of the sun the artists take off the marked cast (sun_scale.hlsli), and off all that
// lies within the region (bake_light.hlsli, SunWithin). The share of their light that is shown with ours, and what they
// leave of it on the surfaces marked for that (fill_light.hlsli).
static const uint kSunTakenAt = 40, kSunRegionAt = 44, kFillAt = 48, kFillDimAt = 52;

float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

uint BinOfLevel(float level) {
  return uint(clamp((log2(level) - kLevelLogMin) / kLevelLogStep, 0.0, float(kLevelBins - 1)));
}

float LevelOfBin(uint bin) { return exp2(kLevelLogMin + (bin + 0.5) * kLevelLogStep); }
