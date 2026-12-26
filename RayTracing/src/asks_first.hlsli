// For the passes that look in every frame for what is hardly ever there (body_marks.hlsl, ray_lift.hlsl): one pixel in
// four asks first, others in each of four frames. In every one of them two in each row and each column of 8 pixels ask,
// so a line a pixel wide is found in the first, up or across. SPDX-License-Identifier: MIT

static const uint kFirstInRow[4] = {0, 2, 1, 3};

bool AsksFirst(uint2 at, uint frame) { return ((at.x + kFirstInRow[at.y & 3u] + frame) & 3u) == 0; }
