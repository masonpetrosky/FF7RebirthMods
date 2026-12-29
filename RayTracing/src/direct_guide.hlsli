// Which lamps the places round a pixel saw a moment ago (direct_light.hlsl): the rays go to those, and
// all the others share one, by which a lamp that comes into view is found. A tile of 8 x 8 pixels keeps a short list,
// made after each frame's light from what the pixels in and round it saw (DirectLightGuide). It only says where the rays
// go: a lamp that is not on it counts as much as ever, by a rarer ray that weighs more.
// After Epic's MegaLights (Narkowicz and Costa, SIGGRAPH 2025) and NVIDIA's NEE-AT (RTXPT). In place of
// the reservoir a pixel carried over until 2026-12-28 (ReSTIR), whose samples hang together from frame to frame.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_DIRECT_GUIDE_HLSLI
#define FF7RT_DIRECT_GUIDE_HLSLI

#ifndef GUIDE_HIDDEN_SHARE
#define GUIDE_HIDDEN_SHARE 0.25  // the lamps off the list count for so much of the light of those on it, in the draw
#endif
#ifndef GUIDE_ASK
#define GUIDE_ASK 0.25  // a pixel has the shared ray as often as what it asks about weighs against this much of the light
#endif
#ifndef GUIDE_SLOTS
#define GUIDE_SLOTS 2  // where there are many lamps, so many of the strongest listed ones have a ray of their own
#endif
#ifndef GUIDE_WALK
#define GUIDE_WALK 24  // a cell with more lamps than this is not gone through: its listed lamps, and some by lot
#endif
#ifndef GUIDE_TRIES
#define GUIDE_TRIES 8  // so many by lot
#endif
static const uint kGuideWalkMost = 256u;  // nor is one with more than this where there is no list to go by
static const float kGuideDim = 0.02;  // of white: a place no brighter than this asks the others as they come

uint2 GuideTiles() { return uint2((width + 7u) / 8u, (height + 7u) / 8u); }
uint GuideListAt(uint parity, uint2 tile) {
  const uint2 tiles = GuideTiles();
  return kStateView + kStatePlanes * plane_bytes + ((parity * tiles.y + tile.y) * tiles.x + tile.x) * kGuideTileBytes;
}

// An entry: the lamp's index in the frame it was made (16 bits), the frames it has left (above); 0 none.
struct Guide {
  bool known;
  uint4 a, b, c, d;
};

Guide LoadGuide(float3 world, uint2 rect, uint parity) {
  Guide g = (Guide)0;
  float2 last;
  float expected;
  if ((flags & (kFlagFresh | kFlagCut)) != 0 || !LastViewPixel(world, rect, last, expected)) return g;
  const int2 q = int2(floor(last + 0.5));
  if (any(q < 0) || any(q >= int2(rect))) return g;
  const uint at = GuideListAt(parity, uint2(q) >> 3);
  g.known = true;
  g.a = State.Load4(at);
  g.b = State.Load4(at + 16);
  g.c = State.Load4(at + 32);
  g.d = State.Load4(at + 48);
  // (Index + 1, so that an empty entry is no lamp.)
  g.a = select(g.a != 0, (g.a & 0xFFFFu) + 1u, 0u);
  g.b = select(g.b != 0, (g.b & 0xFFFFu) + 1u, 0u);
  g.c = select(g.c != 0, (g.c & 0xFFFFu) + 1u, 0u);
  g.d = select(g.d != 0, (g.d & 0xFFFFu) + 1u, 0u);
  return g;
}

// Whether a lamp of this frame is on the list. One that was not there the frame before counts as `new_too` says: nobody
// has looked for it yet.
bool Listed(Guide g, uint lamp, bool new_too) {
  uint then = lamp;
  if ((flags & kFlagRemap) != 0) {
    then = LampRemap.Load((prev_lamp_count + lamp) * 4);
    if (then >= prev_lamp_count) return new_too;
  }
  const uint4 want = then + 1u;
  return any(g.a == want) || any(g.b == want) || any(g.c == want) || any(g.d == want);
}

// The list's k-th lamp by this frame's numbers, ~0 none.
uint ListedLamp(Guide g, uint k) {
  const uint4 of = k < 8u ? (k < 4u ? g.a : g.b) : (k < 12u ? g.c : g.d);
  const uint then = of[k & 3u];
  if (then == 0u) return ~0u;
  const uint now = (flags & kFlagRemap) != 0 ? (then <= prev_lamp_count ? LampRemap.Load((then - 1u) * 4) : ~0u) : then - 1u;
  return now < lamp_count ? now : ~0u;
}

// The lamps a pixel saw this frame, up to four, for its tile's list: 16 bits each, 0xFFFF none.
static uint2 g_seen_lamps = 0xFFFFFFFFu;
static uint g_seen_count = 0;
void NoteSeen(uint lamp) {
  if (g_seen_count >= 4u) return;
  const uint shift = (g_seen_count & 1u) * 16u;
  const uint word = (g_seen_lamps[g_seen_count >> 1] & ~(0xFFFFu << shift)) | ((lamp & 0xFFFFu) << shift);
  if (g_seen_count < 2u) g_seen_lamps.x = word;
  else g_seen_lamps.y = word;
  ++g_seen_count;
}
uint SeenAt(uint index) { return kStateView + kSeenPlane * plane_bytes + index * 8u; }
void StoreSeen(uint index) { State.Store2(SeenAt(index), g_seen_lamps); }

#endif
