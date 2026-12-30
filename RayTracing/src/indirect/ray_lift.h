// Where a view's ray lifts (ray_lift.hlsl) lie, and what a pixel's byte of them says: for scene_fit.cpp, the pass that
// writes them and the shaders that read them (surface_rays.hlsli, OverOurs). SPDX-License-Identifier: MIT

#ifndef FF7RT_RAY_LIFT_H
#define FF7RT_RAY_LIFT_H

#include "geometry/body_marks.h"

// In the scene fit's buffer behind the view's body marks, a byte a pixel, rows of whole words. Behind them as many
// more, the lifts as each pixel found its own (LiftRays), which the pass's second half reads (SpreadLifts).
#define FF7RT_RAY_LIFTS_ROW(width) (((width) + 3u) >> 2)
#define FF7RT_RAY_LIFTS_AT(width, height) (FF7RT_BODY_MARKS_AT + FF7RT_BODY_MARKS_ROW(width) * (height))
#define FF7RT_RAY_LIFTS_FOUND_AT(width, height) \
  (FF7RT_RAY_LIFTS_AT(width, height) + FF7RT_RAY_LIFTS_ROW(width) * (height))
// Behind them, a bit a pixel in rows as the body marks', the bright surfaces (body_marks.hlsl, Bright).
#define FF7RT_BRIGHT_MARKS_AT(width, height) \
  (FF7RT_RAY_LIFTS_FOUND_AT(width, height) + FF7RT_RAY_LIFTS_ROW(width) * (height))
// Whether the view has any of these: this word before the marks holds the tag and the words of a row, else anything but
// the tag.
#define FF7RT_RAY_LIFTS_HEAD 255
#define FF7RT_RAY_LIFTS_TAG 0x4C490000u
// A byte: 0, the rays start over the drawn surface as they are; else its low seven bits n are a length of
// 1 mm * 2^((n - 1) / 8), up to 55 m in steps of 9%, along the surface's normal, or toward the camera with this bit.
#define FF7RT_RAY_LIFT_STEPS 8.0f
#define FF7RT_RAY_LIFT_TOWARD_CAMERA 0x80u
// The faces that matter, by their height over the surface in cm: up to this part of its distance from the camera,
// within these limits. In a harbour the game was streaming in, nine tenths of the faces our scene had before the
// picture's were no higher than 2% of the distance, the quay's no higher than 5%.
#define FF7RT_RAY_LIFT_PART 0.05f
#define FF7RT_RAY_LIFT_NEAR 5.0f
#define FF7RT_RAY_LIFT_FAR 1600.0f
// The camera's ray runs along a floor: a face `h` over it is met h / slope before it, no farther than this slope says,
// nor past half the way to the camera.
#define FF7RT_RAY_LIFT_SLOPE 0.1f
// How far round it, in pixels, a pixel takes the others' lifts into account (whole words of them: a multiple of 4).
#define FF7RT_RAY_LIFT_SPREAD 8
// For the log, two of the verdict's words (scene_fit.hlsl): the view's pixels with a lift, counted while they are
// found, and the view's before.
#define FF7RT_RAY_LIFTS_SUM 57
#define FF7RT_RAY_LIFTS_SEEN 56

#endif
