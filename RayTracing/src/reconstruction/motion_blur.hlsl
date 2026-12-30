// The game's motion blur, drawn after DLSS Ray Reconstruction instead of before it (src/reconstruction/motion_blur.hpp).
//
// Keep, at the game's first motion blur draw: the colour it is about to blur, and how things move, from the textures and
// constants the game has bound there. Unpack, before Ray Reconstruction: the colour as the texture it reads, the motion
// as textures. Blur, after it, twice: a reconstruction filter along the motion (McGuire et al. 2012, "A Reconstruction
// Filter for Plausible Motion Blur", in the two passes the game makes of it: a short one, then one whose steps are as
// long as the first one's whole reach) on the picture at the size of the screen.
//
// The game takes 4 samples a side at random places of their steps, whose grain its upscaler then averages. Nothing
// comes after this one: its samples lie in the middle of their steps, so that the short pass covers one step of the
// long one and the two together are an even mean, without grain (motion_blur_test: 0.1% from the true mean, where
// random places are 2%). And each surface is blurred over its own motion, not over the longest one near it: the game's
// weights leave what is slower than that partly sharp, and its short pass, cut to the same share, does not reach from
// one sample of the long one to the next: fine lines in Cloud's hair as he turns.
//
// The game's textures, a render pixel (docs/recon.md, "What the game blurs before the upscaler"): VelocityFlat, how far
// the pixel moves (x) and its depth (z); VelocityTile, for each 16x16 of them, the shortest (xy) and the longest (zw)
// motion of its neighbourhood. MotionBlurContext.x turns both into render pixels, .y is the longest there is.
// SPDX-License-Identifier: MIT

cbuffer Constants : register(b0) {
  uint2 render;  // the colour the game blurs, in pixels
  uint2 shown;   // the picture blurred here (Blur)
  uint second;   // Blur: its second pass
};

static const uint kTile = 16;
static const uint kHeader = 16;  // bytes: MotionBlurContext.xy, then two words unused

uint2 Tiles() {
  return (render + kTile - 1) / kTile;
}

uint TileAt(uint2 tile) {
  return kHeader + (tile.y * Tiles().x + tile.x) * 8;
}

uint PixelAt(uint2 pixel) {  // the colour in two words, then the motion in one
  const uint2 tiles = Tiles();
  return kHeader + tiles.x * tiles.y * 8 + (pixel.y * render.x + pixel.x) * 12;
}

#if defined(KEEP)

cbuffer Game : register(b1) {
  float4 game[23];  // its blur's $Globals: [22] MotionBlurContext
};
Texture2D<float4> Colour : register(t0);
Texture2D<float4> VelocityFlat : register(t1);
Texture2D<float4> VelocityTile : register(t2);
RWByteAddressBuffer Kept : register(u0);

uint Halves(float2 v) {
  const uint2 h = f32tof16(v);
  return h.x | h.y << 16;
}

[numthreads(8, 8, 1)]
void Keep(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= render)) return;
  if (all(id.xy == 0)) Kept.Store4(0, uint4(asuint(game[22].xy), 0, 0));
  if (all(id.xy < Tiles())) {
    const float4 tile = VelocityTile.Load(int3(id.xy, 0));
    Kept.Store2(TileAt(id.xy), uint2(Halves(tile.xy), Halves(tile.zw)));
  }
  // (A colour that is no number, or an endless one, would stay in Ray Reconstruction's history.)
  const float3 colour = min(max(Colour.Load(int3(id.xy, 0)).rgb, 0.0), 65000.0);
  const float4 flat_motion = VelocityFlat.Load(int3(id.xy, 0));
  Kept.Store3(PixelAt(id.xy), uint3(Halves(colour.rg), Halves(float2(colour.b, 1.0)), Halves(flat_motion.xz)));
}

#elif defined(UNPACK)

ByteAddressBuffer Kept : register(t0);
RWTexture2D<float4> Sharp : register(u0);
RWTexture2D<float2> Motion : register(u1);
RWTexture2D<float4> Longest : register(u2);

float2 Halves(uint word) {
  return f16tof32(uint2(word & 0xFFFF, word >> 16));
}

[numthreads(8, 8, 1)]
void Unpack(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= render)) return;
  if (all(id.xy < Tiles())) {
    const uint2 tile = Kept.Load2(TileAt(id.xy));
    Longest[id.xy] = float4(Halves(tile.x), Halves(tile.y));
  }
  const uint3 pixel = Kept.Load3(PixelAt(id.xy));
  Sharp[id.xy] = float4(Halves(pixel.x), Halves(pixel.y));
  // The motion of the nearest surface within a pixel, as upscalers take it: a frame's cut-out hair has it in some of its
  // pixels alone, and those without it would stay as sharp dots along a moving strand.
  float2 nearest = Halves(pixel.z);
  [unroll] for (int i = 0; i < 9; ++i) {
    const int2 at = clamp(int2(id.xy) + int2(i % 3, i / 3) - 1, 0, int2(render) - 1);
    const float2 there = Halves(Kept.Load(PixelAt(at) + 8));
    if (there.y < nearest.y) nearest = there;
  }
  Motion[id.xy] = nearest;
}

#else

Texture2D<float4> Colour : register(t0);
Texture2D<float2> Motion : register(t1);
Texture2D<float4> Longest : register(t2);
ByteAddressBuffer Kept : register(t3);
RWTexture2D<float4> Out : register(u0);
SamplerState Linear : register(s0);

static const uint kSteps = 6, kMostSteps = 16;  // samples a side in each pass

float3 ColourAt(float2 pixel) {
  return Colour.SampleLevel(Linear, pixel / shown, 0).rgb;
}

float2 MotionAt(float2 pixel) {
  return Motion.Load(int3(clamp(int2(pixel * render / shown), 0, int2(render) - 1), 0));
}

// How much of a sample `i` steps away (at the middle of its step) lies within `half_length` steps of motion.
float Covers(float half_length, uint i) {
  return i == 0 ? saturate(2 * half_length - 1) : saturate(half_length - i);
}

// The longest motion about a pixel, and in `least` how long the shortest one is: the longest of the four tiles around
// it, in a direction that turns evenly from the one tile to the next, so that their edges do not show.
float2 LongestAt(float2 pixel, out float least) {
  const float2 at = pixel * render / shown / kTile - 0.5;
  const int2 first = int2(floor(at));
  const float2 part = at - first;
  float2 along = 0, longest = 0;
  float most = 0;
  least = 1e9;
  float4 tiles[4];
  uint i;
  [unroll] for (i = 0; i < 4; ++i) {
    tiles[i] = Longest.Load(int3(clamp(first + int2(i & 1, i >> 1), 0, int2(Tiles()) - 1), 0));
    const float length2 = dot(tiles[i].zw, tiles[i].zw);
    if (length2 > most) most = length2, longest = tiles[i].zw;
    least = min(least, length(tiles[i].xy));
  }
  [unroll] for (i = 0; i < 4; ++i) {
    const float2 share = lerp(1 - part, part, float2(i & 1, i >> 1));
    along += tiles[i].zw * share.x * share.y * (dot(tiles[i].zw, longest) < 0 ? -1.0 : 1.0);  // (to and fro is one)
  }
  const float turned = length(along);
  return turned > 0 ? along * (sqrt(most) / turned) : longest;
}

[numthreads(8, 8, 1)]
void Blur(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= shown)) return;
  const float3 here = Colour.Load(int3(id.xy, 0)).rgb;
  const float2 pixel = id.xy + 0.5;
  const float2 context = asfloat(Kept.Load2(0)) * shown.x / render.x;  // to pixels of the screen
  float least;
  const float2 along = LongestAt(pixel, least) * context.x;
  const float reach2 = dot(along, along);
  if (!(reach2 > 1.0)) {  // nothing near moves by a pixel
    if (second == 0) Out[id.xy] = float4(here, 1.0);
    return;
  }
  const float reach = sqrt(reach2);
  const bool alike = least * context.x > 0.9 * reach;
  const uint steps = alike ? kSteps : min(kSteps + uint(reach / 12.0), kMostSteps);
  const float2 move = along * (second != 0 ? 0.5 / steps : 0.25 / (steps * steps));  // a step
  float3 sum = 0;
  uint i;
  if (alike) {
    for (i = 0; i < steps; ++i) {
      sum += ColourAt(pixel + move * (i + 0.5)) + ColourAt(pixel - move * (i + 0.5));
    }
    sum /= 2 * steps;
  } else {
    // Two layers. What lies before the pixel, or beside it on the same surface, passes over it for the share of the
    // frame that its own motion gives; for the rest one sees the pixel's surface and, as far as that one moves, what it
    // uncovers. The first pass covers no more than the second one's step.
    const float limit = context.y * 0.036;
    const float to_steps = 0.5 / length(move), most = second != 0 ? 1e9 : steps;
    const float2 centre = MotionAt(pixel);
    const float own = min(min(centre.x * context.x, limit) * to_steps, most);
    float before = 0;                                // the share of what passes over it
    float behind = 2 * (1 - Covers(own, 0)) + 1e-3;  // the weight of its own surface's samples: itself so far
    float3 behind_sum = behind * here;
    for (i = 0; i < steps; ++i) {
      [unroll] for (int side = -1; side <= 1; side += 2) {
        const float2 at = pixel + side * move * (i + 0.5);
        const float2 there = MotionAt(at);
        const float moves = min(min(there.x * context.x, limit) * to_steps, most);
        const float over = saturate(0.5 - (there.y - centre.y)) * Covers(moves, i) / max(2 * moves, 2.0);
        const float under = saturate(0.5 + (there.y - centre.y)) * Covers(own, i);
        const float3 colour = ColourAt(at);
        sum += over * colour;
        before += over;
        behind_sum += under * colour;
        behind += under;
      }
    }
    if (before > 1) sum /= before, before = 1;
    sum += (1 - before) * behind_sum / behind;
  }
  Out[id.xy] = float4(lerp(here, sum, saturate(reach - 1.0)), 1.0);
}

#endif
