// Tests of the frame capture's (its toggle capture_test; probe_flags' bits from kCaptureTestsShift on): what they leave of
// a reflection.
//   1       one ray alone on the first frame of a shot, no direction exchange (path_indirect.hlsl)
//   2       the game's own, its screen-space reflections and captures, in place of ours (with skip_ssr=0)
//   4       the captures alone, as where our ray sees the sky
//   8       the first diffuse ray alone for a rough reflection in multi-ray modes
//           in single-ray mode, omit the extra diffuse rays on the first frame, keep shared reflections
//   16, 32  these on the even, on the odd squares of 64 x 64 rendered pixels alone, for people who never stand still
// (The water's pass has others of its own: water_reflect.hlsl.)
// SPDX-License-Identifier: MIT

#ifndef FF7RT_CAPTURE_TESTS_HLSLI
#define FF7RT_CAPTURE_TESTS_HLSLI

uint SquareTest(uint tests, uint2 pixel) {
  const uint square = ((pixel.x >> 6) ^ (pixel.y >> 6)) & 1;
  return (tests & 48u) == 0 || (tests & (16u << square)) != 0 ? tests : 0;
}

#endif
