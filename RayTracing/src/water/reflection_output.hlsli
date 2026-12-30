// SPDX-License-Identifier: MIT

#if !ACCUMULATE
RWByteAddressBuffer Output : register(u1);  // the game's SSR texture, half4 a pixel: its own values until we write ours
#endif

// A pixel's reflection for the game's composite: our rays' light and what of the game's captures is to be added to it,
// `alpha` - 2 of them (composite_patch.cpp, PatchSpecular): none, for they are baked. (Of a comparison's, the sky our
// rays saw.)
[numthreads(8, 8, 1)] void ReflectRrOut(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect)) return;
  const uint idx = ReflectIndex(id.xy);
  const bool worked = Worked();
#if !ACCUMULATE
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  float level = 1.0;  // what the player lifts it by
  bool capture_only = false, game_only = false;
  const uint hit_word = worked ? WorkBuf.Load(HitAt() + idx * 4) : asuint(kNoHit);
  if (worked) {
    const float4 b = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(saturate(b.a) * 255)) & 15u;
    const uint test = SquareTest(probe_flags >> kCaptureTestsShift, pixel) & 6u;
    const float roughness = GameRoughness(b.b, model);
    const uint tier = WorkBuf.Load(kWorkedAt) >> 8;  // (path_indirect.hlsl's, and 1; 0: rays of its own for each)
    const bool shares = model == kGameHair ||
                        (tier != 0 && !OwnReflection(model, GameMetallic(b.r, model), roughness, tier - 1));
    const float broad = shares ? 1.0 : BroadLobe(roughness);
    game_only = test == 2;
    // (What a mirror shows is lifted already where it stands: SeenLight.)
    level = exp2(broad * log2(max(BouncedLevel(), 1e-3)));
    capture_only = test == 4;
  }
  const uint hit_pitch = rays_and_frame & 0xFFFFu;
  if (hit_pitch != 0) {
    const uint hit_at = (((out_pitch & 0xFFFFu) * (out_pitch >> 16) * 8 + 511) & ~511u);
    // Its sign is the path-traced form's mark of a character's glossy part (ReflectHold), no part of the distance.
    const float hit = worked && !game_only && !capture_only ? abs(asfloat(hit_word)) : kNoHit;
    if (pixel.x < hit_pitch && pixel.y < (out_pitch >> 16))
      Output.Store(hit_at + (pixel.y * hit_pitch + pixel.x) * 4, asuint(hit));
  }
  if (worked && (WorkBuf.Load(kWorkedAt) & 2u) != 0) {  // a picture of path_indirect.hlsl's alone: none of either
    if (pixel.x < (out_pitch & 0xFFFFu) && pixel.y < (out_pitch >> 16))
      Output.Store2((pixel.y * (out_pitch & 0xFFFFu) + pixel.x) * 8, uint2(0, f32tof16(2.0) << 16));
    return;
  }
  if (game_only) return;
#endif
  if (!worked) return;
  const uint2 s2 = WorkBuf.Load2(FrameAt() + idx * 8);
  const float4 sample = float4(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y), f16tof32(s2.y >> 16));
  const float w = abs(sample.w);
  if (!(w > 0)) return;
#if ACCUMULATE
  AddReflection(id.xy, sample.w <= -1.5 ? float4(sample.rgb, 1.0) : float4(sample.rgb, w));
#else
  // sample.w <= -1.5: pre-normalized PathIndirect sample carrying exact fractional sky cubemap weight -(sample.w + 2).
  const bool frac_sky = sample.w <= -1.5;
  const float3 r = frac_sky ? sample.rgb : (sample.rgb / w);
  const float f = frac_sky ? max(0.0, -(sample.w + 2.0)) : (sample.w < 0 ? 1.0 : 0.0);
  const uint pitch = out_pitch & 0xFFFFu, rows = out_pitch >> 16;
  if (!all(isfinite(r)) || pixel.x >= pitch || pixel.y >= rows) return;
  const uint at = (pixel.y * pitch + pixel.x) * 8;
  float4 ours = float4(max(r, 0) * pre_exposure, SkyToComposite() ? f : 0.0);  // the light, and of the captures
  ours *= level;
  if (capture_only) ours = float4(0, 0, 0, 1);
  Output.Store2(at, uint2(f32tof16(min(ours.r, 60000)) | (f32tof16(min(ours.g, 60000)) << 16),
                          f32tof16(min(ours.b, 60000)) | (f32tof16(2 + ours.a) << 16)));
#endif
}
