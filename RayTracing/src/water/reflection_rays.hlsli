// SPDX-License-Identifier: MIT

// Whether the pixel at `offset` (roughness `roughness`) traces this frame by its rate.
bool ReflectTraces(uint2 offset, float roughness) {
  const uint shift = roughness >= kReflectRougher ? 24 : roughness >= kReflectCutoff ? 2 : 0;
  const uint rate = (samples_pitch >> shift) & 3u, frame = rays_and_frame >> 16;
  static const uint kTurn[4] = {0, 3, 1, 2};               // a 2 x 2 block's pixels in turn, the diagonals first
  static const uint kTurn8[8] = {0, 5, 3, 6, 1, 4, 2, 7};  // a 2 x 4 block's, spread
  if (rate == 0) return true;
  if (rate == 1) return ((offset.x + offset.y + frame) & 1) == 0;
  if (rate == 2) return ((offset.x & 1) | ((offset.y & 1) << 1)) == kTurn[frame & 3];
  return ((offset.x & 1) | ((offset.y & 3) << 1)) == kTurn8[frame & 7];
}

// The pixel's ray(s) this frame: float4(w L, w), w = F G2 / G1 (0 below the shading surface; L 0 below the geometric);
// with the sky left to the composite (1 ray, full reach), a first ray that reaches it brings back no sky and its w is
// given negative. On characters and props (rays_and_frame bits 0-3: rays for smooth/metallic parts, bits 4-6: reach
// code), traces up to `reach` with the far field from the cascades (session 64: Cloud's metallic sword while running).
float4 ReflectRay(uint2 offset, out float hit) {
  hit = kNoHit;
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(offset, s, roughness, v, nov)) return 0;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const uint frame = rays_and_frame >> 16;
  const uint char_rays = rays_and_frame & 15u, reach_code = (rays_and_frame >> 4) & 7u;
  uint rays = 1;
  float reach = 0;
  bool is_char = false;
  if (char_rays > 0 || reach_code > 0) {
    if (IsCharacterSurface(s.surface)) {
      is_char = true;
      const float4 b = GBufferB.Load(int3(pixel, 0));
      const float metallic = GameMetallic(b.r, uint(round(saturate(b.a) * 255)) & 15u);
      const bool glossy = metallic > 0.25 || roughness < 0.5;
      if (char_rays > 0 && glossy) rays = char_rays;
      reach = CharacterReach(reach_code, glossy);
    }
  }
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const bool sky_out = SkyToComposite();
  const bool single_sky_out = sky_out && rays == 1 && reach == 0;
  const float3 sky = BounceSky();
  uint model = 0;
  const float f0 = ReflectF0(offset, model);
  const float emissive_cap = ReflectEmissiveCap(alpha, model, is_char);
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 v_local = float3(dot(v, s.tangent), dot(v, s.bitangent), nov);
  float3 sum_rgb = 0;
  float sum_w = 0, hit_sum = 0, hit_w = 0;
  bool single_missed_sky = false;
  [loop] for (uint i = 0; i < rays; ++i) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^
                      Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ (0x7E1Fu + i * 0x9E3779B9u))));
    const float2 u = float2(Random(state), Random(state));
    const float3 h_local = SampleGgxVndf(v_local, alpha, u);
    const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
    const float voh = dot(v, h);
    const float3 l = 2 * voh * h - v;
    const float nol = dot(s.normal, l);
    if (nol > 0) {
      const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
      sum_w += w;
      if (dot(l, s.geometric) > 0) {
        float first_t;
        float3 first_normal;
        float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                                 Characters() ? 0xFFu : kStatic, !single_sky_out, reach, 0, true, emissive_cap);
        if (first_t >= 0 || !single_sky_out) rad = ThroughMist(ray_origin, l, MistWay(first_t, reach), rad, state);
        sum_rgb += w * rad;
        if (single_sky_out && first_t < 0) single_missed_sky = true;
        if (first_t >= 0) {
          hit_sum += w * first_t;
          hit_w += w;
        }
      } else {
        hit_w += w;  // below geometric surface: self-occluded at t = 0, not sky at kNoHit
      }
    }
  }
  // On moving characters with cascade far-field, report hit = 0 so DLSS-RR follows the character's own motion vectors
  // instead of projecting a static-world parallax point across a swinging sword or limb (session 64).
  if (is_char && reach > 0)
    hit = 0;
  else if (hit_w > 0)
    hit = hit_sum / hit_w;
  const float inv = 1.0 / float(rays);
  float4 value = float4(sum_rgb * inv, sum_w * inv);
  if (single_missed_sky) value.w = -value.w;
  return value;
}

#if REFLECT_RR_CHAR || REFLECT_HOLD

// Build 58 (session 90: as Cloud stopped, the sword's sway flipped it between the two forms, and each turn back to all
// the way was a fresh traced signal on a part still moving, which RR showed as foil): a glossy part's own motion held.
// Each listed glossy pixel keeps a hold, in one of two words a pixel after the hit distances by the histories' parity
// (WriteParity: Remember turns it each frame ours ran), the frame's low 16 bits and the hold as a half: its own
// motion's share of build 55's form times kHoldMax this frame, or the hold where its surface was last frame less
// kHoldStep, whichever is more (that word taken only from the frame before: its frame 1 or 2 back, should the game's
// count step by two, not a pixel that held no glossy part then and kept an older word). The form takes the hold up to
// 1: a part keeps build 55's form (kHoldMax - 1) / kHoldStep frames after it last moved (16, a quarter second at the
// game's 64 a second) and then turns back to all the way over 1 / kHoldStep more, still by then, so RR's history holds
// through the turn.
static const float kHoldMax = 2, kHoldStep = 1.0 / 16;
uint HoldAt(uint parity) { return HitAt() + ReflectPixels() * (kReflectionHitStride + parity * kReflectionHoldStride); }
// A glossy pixel's own motion and form into the frame's counts (kMotionAt; build 59): an atomic a bin a wave.
void CountMotion(bool kept, float own, float form) {
  const uint bin = kept ? min(uint(own * 2), kMotionBins - 1) : kMotionUnkept;
  bool counted = false;
  [loop] while (!counted) {
    const uint first = WaveReadLaneFirst(bin);
    if (bin == first) {
      const uint n = WaveActiveCountBits(true);
      if (WaveIsFirstLane()) WorkBuf.InterlockedAdd(kMotionAt + first * 4, n);
      counted = true;
    }
  }
  const uint held = WaveActiveCountBits(form >= 0.5);
  const uint share = WaveActiveSum(uint(round(form * 256)));
  if (WaveIsFirstLane()) {
    if (held > 0) WorkBuf.InterlockedAdd(kMotionAt + kMotionHeld * 4, held);
    if (share > 0) WorkBuf.InterlockedAdd(kMotionAt + kMotionHeldSum * 4, share);
  }
}
// `last_index`: the pixel the part's surface had last frame (the view rect's index), `last_fresh` where that pixel kept
// a hold then (it was a glossy part's too). `afresh` (ReflectHold's, in a frame that starts afresh: a camera cut's
// first, where the last view is another shot's and the motion against it means nothing): the hold starts at 1, the
// part held this frame and back to all the way over the next 1 / kHoldStep unless it moves.
float HeldMotion(uint2 offset, float3 translated, uint frame, bool afresh, out uint last_index, out bool last_fresh) {
  float own;
  float2 last;
  const bool kept = OwnMotion(offset, translated, own, last);
  const float own_share = saturate((own - kStillPixels) / (kMovingPixels - kStillPixels));
  // Fast camera turns while running rotate the specular reflection lobe across the scene twice as fast as the camera;
  // blend glossy character surfaces into the smooth cascade far-field during rapid screen-space motion (> 6..14 px).
  const float screen_motion = kept ? length(float2(offset) - last) : 0;
  const float cam_share = saturate((screen_motion - 6.0) / 8.0);
  float hold = afresh ? 1 : max(own_share, cam_share) * kHoldMax;
  const uint2 rect = RectSize();
  const int2 q = int2(floor(last + 0.5));
  const uint write = WriteParity();
  last_index = 0;
  last_fresh = false;
  if (kept && !Fresh() && all(q >= 0) && all(q < int2(rect))) {
    last_index = uint(q.y) * rect.x + uint(q.x);
    const uint word = WorkBuf.Load(HoldAt(write ^ 1u) + last_index * 4);
    const uint age = (frame - (word >> 16)) & 0xFFFFu;
    last_fresh = age == 1 || age == 2;
    if (last_fresh) hold = max(hold, f16tof32(word) - kHoldStep);
  }
  WorkBuf.Store(HoldAt(write) + ReflectIndex(offset) * 4, ((frame & 0xFFFFu) << 16) | f32tof16(hold));
  CountMotion(kept, own, saturate(hold));
  return saturate(hold);
}
float HeldMotion(uint2 offset, float3 translated, uint frame) {
  uint last_index;
  bool last_fresh;
  return HeldMotion(offset, translated, frame, false, last_index, last_fresh);
}

#endif
