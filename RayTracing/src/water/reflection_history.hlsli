// SPDX-License-Identifier: MIT

// The game's motion vectors (GBufferVelocityTexture, the SSR draw's): a moving object's own motion in clip space, 0
// where the camera's alone moves the pixel. As the game's SSR decodes them (its DXIL, Kalm 14550): (texel - 32768 /
// 65535) x 4.00018, within +-2; the last frame saw the pixel's surface at its clip position less that.
Texture2D<float2> Velocity : register(t13);

// Where the game's motion vectors put the surface at `offset` in the last frame's pixels; false where none are bound or
// the game marks the pixel still. The game writes them without the frames' jitter (its base pass, e.g. the Kalm
// capture's skinned draw 12361: TemporalAAJitter.zw - .xy plus this frame's clip position less the last frame's, both
// by their jittered projections), while a pixel's centre and the last frame's pixels are the jittered images': so this
// frame's jitter comes off and the last frame's goes on (TemporalAAJitter: the projection's offset in clip space, .xy
// this frame's, .zw the last's; since build 58, session 90: up to a pixel either way before).
bool LastPixelByMotion(uint2 offset, out float2 last_pixel) {
  last_pixel = 0;
  if (!VelocityBound()) return false;
  const float2 e = Velocity.Load(int3(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset, 0));
  if (e.x == 0) return false;
  const float2 motion = clamp((e - 32768.0 / 65535.0) * 4.00018310546875, -2, 2);
  const float4 jitter = ViewRows[FF7RT_ROW_TEMPORAL_AA_JITTER];
  const float2 rect = float2(RectSize());
  const float2 uv = (float2(offset) + 0.5) / rect;
  const float2 last = float2(uv.x * 2 - 1, 1 - uv.y * 2) - motion - (jitter.xy - jitter.zw);
  last_pixel = float2(last.x * 0.5 + 0.5, 0.5 - last.y * 0.5) * rect - 0.5;
  return true;
}

// How far the surface at `offset` (`translated`: its point, translated world) moved on its own since the last frame, in
// render pixels (build 57, session 89: Cloud's sword swinging as he runs), and where it was then (`last_pixel`, the
// last frame's pixels): where the game's motion vectors put it (LastPixelByMotion) against where the last view
// (RememberView's, kPrevAt) saw that point had it held still. False where the last view was not kept; `own` 0 where no
// motion vectors are bound or the game marks the pixel still (`last_pixel` then the camera's alone). Both jittered
// since build 58, so a still surface reads about 0 (build 57's up to a pixel, its kStillPixels 1.5 and kMovingPixels 4).
// Build 59 (session 91: build 58's 0.5 and 1.5 held the form through the sway as Cloud stands after a run, 0.15-1 pixel
// a frame on the blade, which RR keeps clean all the way, build 56): from 1.5 pixels, build 55's form fully held from
// 2.25 (kHoldMax), wholly this frame from 3.
// Build 59/72: tuned for both 60 and 90-120 fps (idle sway stays < 1.0 px; running at 95 fps is 1.2-2.2 px/frame).
static const float kStillPixels = 1.1, kMovingPixels = 2.2;
bool OwnMotion(uint2 offset, float3 translated, out float own, out float2 last_pixel) {
  own = 0;
  float expected;
  uint parity;
  if (!LastViewPixel(kPrevAt, translated - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, last_pixel, expected, parity))
    return false;
  float2 moved;
  if (LastPixelByMotion(offset, moved)) {
    own = length(moved - last_pixel);
    last_pixel = moved;
  }
  return true;
}

// A pixel's history: R and the sum of w; the distance from the camera (cm; below 0 the sky); whether it traces this
// frame; the composite's roughness; the share of w whose first ray reached the sky; the shading normal; the rays behind
// it (decayed as w). Packed in 16 bytes: R as halves rounded at random (RandomHalf: a long history keeps its small
// steps), w a half; the distance in metres a half, kTraced, the roughness in 7 bits, the sky's share in 8 rounded at
// random; the normal on the octahedron in 12 bits an axis, the rays in 8 rounded at random.
struct History {
  float3 r;
  float w;
  float distance;
  bool traced;
  float roughness;
  float sky;
  float3 n;
  float rays;
};

History UnpackHistory(uint4 v) {
  History h;
  h.r = float3(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y));
  h.w = f16tof32(v.y >> 16);
  h.distance = f16tof32(v.z) * 100;
  h.traced = (v.z & kTraced) != 0;
  h.roughness = float((v.z >> 17) & 127u) / 127;
  h.sky = float(v.z >> 24) / 255;
  h.n = DirectionFromOct(float2(v.w & 0xFFFu, (v.w >> 12) & 0xFFFu) / 4095 * 2 - 1);
  h.rays = float(v.w >> 24);
  return h;
}

// A value in [0, top] as a whole number, up or down at random by how near each is (right on average).
uint RandomRound(float v, float top, inout uint state) {
  v = clamp(v, 0, top);
  const float lo = floor(v);
  return uint(lo) + (Random(state) < v - lo ? 1u : 0u);
}

uint4 PackHistory(History h, inout uint state) {
  const uint2 q = uint2(saturate(OctFromDirection(h.n) * 0.5 + 0.5) * 4095 + 0.5);
  return uint4(RandomHalf(h.r.r, state) | (RandomHalf(h.r.g, state) << 16),
               RandomHalf(h.r.b, state) | (f32tof16(min(h.w, 60000)) << 16),
               f32tof16(h.distance / 100) | (h.traced ? kTraced : 0u) | (uint(round(saturate(h.roughness) * 127)) << 17) |
                   (min(RandomRound(h.sky * 255, 255, state), 255u) << 24),
               q.x | (q.y << 12) | (min(RandomRound(h.rays, 255, state), 255u) << 24));
}

// This frame's sample at a pixel, as halves (w negative where the first ray reached the sky).
void StoreSample(uint2 offset, float4 value) {
  value = all(isfinite(value)) ? clamp(value, -60000, 60000) : 0;
  WorkBuf.Store2(FrameAt() + ReflectIndex(offset) * 8,
                      uint2(f32tof16(value.r) | (f32tof16(value.g) << 16), f32tof16(value.b) | (f32tof16(value.w) << 16)));
}
