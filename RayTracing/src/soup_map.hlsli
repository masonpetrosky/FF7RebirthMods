// Where a group's triangles lie in the soup (survey.hpp, SoupMap): in up to kSoupPieces pieces of it, a mesh always
// whole in one. The includer fills s_soup_map: per piece its first triangle within the group and where that one lies;
// pieces not used start at ~0.
// SPDX-License-Identifier: MIT

static const uint kSoupPieces = 8;
static uint2 s_soup_map[kSoupPieces];

// The slot in the soup of the group's triangle `at`.
uint SoupSlot(uint at) {
  uint slot = s_soup_map[0].y + at;
  [unroll] for (uint i = 1; i < kSoupPieces; ++i)
    if (at >= s_soup_map[i].x) slot = s_soup_map[i].y + (at - s_soup_map[i].x);
  return slot;
}
