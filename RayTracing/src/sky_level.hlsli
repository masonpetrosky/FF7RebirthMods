// Stage 5's sky (gi.hlsl, Calibrate and Level): one histogram per colour channel of the sky radiance the calibration
// finds (nits), in log2, kLevelBins bins each (red's, then green's, then blue's).
// SPDX-License-Identifier: MIT

static const uint kLevelBins = 256;
static const float kLevelLogMin = 0;                   // log2 of the first bin's start: 1 nit
static const float kLevelLogStep = 24.0 / kLevelBins;  // to 2^24 nits, about 7% a bin
static const uint kCalibrationStep = 16;               // every 16th pixel each way
static const uint kCalibrationRays = 64;               // a pixel's: Calibrate's thread group, a ray a thread
static const uint kCalibrateEvery = 8;                 // a frame calibrates every 8th row of the grid (gi.hpp's)

float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

uint BinOfLevel(float level) {
  return uint(clamp((log2(level) - kLevelLogMin) / kLevelLogStep, 0.0, float(kLevelBins - 1)));
}

float LevelOfBin(uint bin) { return exp2(kLevelLogMin + (bin + 0.5) * kLevelLogStep); }
