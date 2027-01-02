// SPDX-License-Identifier: MIT
// Shared by the two preparation passes, after PathIndirectBase has finished both lists. A turn of the camera
// without a change in the moving cells' keys needs no help. A small queue costs less to trace directly.
#include "indirect/pixel_lists.hlsli"

bool PrimeMoving() {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 counts = WorkBuf.Load2(kPixelListCountAt + 4u);
  return ProbesWork() && State.Load(kBounceAnewAt) != 0 && counts.x + counts.y >= rect_size.x * rect_size.y / 2u;
}
