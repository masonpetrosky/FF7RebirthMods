// Where a view's body marks (body_marks.hlsl) lie, for scene_fit.cpp and the shaders that read them
// (surface_rays.hlsli, BodyPixel). SPDX-License-Identifier: MIT

#ifndef FF7RT_BODY_MARKS_H
#define FF7RT_BODY_MARKS_H

// In the scene fit's buffer, this many words from its start: behind the verdict's (scene_fit.hpp, kWords).
#define FF7RT_BODY_MARKS_AT 256
// The words of a row of `width` pixels, a bit each.
#define FF7RT_BODY_MARKS_ROW(width) (((width) + 31u) >> 5)
// The rows of pixels a thread group marks, each a word: a character's part of the picture is asked for a group at once.
#define FF7RT_BODY_MARKS_GROUP_ROWS 8

#endif
