// SPDX-License-Identifier: MIT

#if REFLECT_LIST
// Only the small set of reflective pixels needs the normal, geometric normal,
// tangent frame, GGX and hit lighting. Pack them into full waves. The front
// contains moving glossy surfaces that also need motion handling. The back holds
// the remaining samples, with bit 15 set on scenery (our largest width is 7680).
[numthreads(8, 8, 1)] void ReflectList(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  bool trace = false, moving = false, glossy = false;
  if (all(id.xy < rect) && Worked()) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const float device_z = Depth.Load(int3(pixel, 0));
    const float4 b = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(saturate(b.a) * 255)) & 15u;
    const float roughness = GameRoughness(b.b, model);
    const float metallic = GameMetallic(b.r, model);
    trace = device_z > 0 && TakesReflection(model);
    if (trace) {
      if ((rays_and_frame & 0x7fu) != 0) moving = MovingSurface(id.xy, device_z);
      glossy = moving && (metallic > 0.25 || roughness < 0.5);
    } else {
      StoreSample(id.xy, 0);
      WorkBuf.Store(HitAt() + ReflectIndex(id.xy) * 4, asuint(kNoHit));
    }
  }
  const uint packed = id.x | (moving ? 0u : 0x8000u) | (id.y << 16);
  const uint front = WaveActiveCountBits(glossy), prev_front = WavePrefixCountBits(glossy);
  const uint back = WaveActiveCountBits(trace && !glossy), prev_back = WavePrefixCountBits(trace && !glossy);
  uint f = 0, b0 = 0;
  if (WaveIsFirstLane()) {
    if (front) WorkBuf.InterlockedAdd(kCountAt, front, f);
    if (back) WorkBuf.InterlockedAdd(kCountAt + 8, back, b0);
  }
  f = WaveReadLaneFirst(f);
  b0 = WaveReadLaneFirst(b0);
  if (trace) {
    const uint slot = glossy ? f + prev_front : rect.x * rect.y - 1u - (b0 + prev_back);
    WorkBuf.Store(kListAt + slot * 4, packed);
  }
}

#elif REFLECT_RR

// Direct 2D RR-form reflection pass (no history, no Classify): traces 1 coherent GGX ray per environment pixel
// in 8x8 tiles (NO_REACH=1) and wave-compacts character pixels into kListAt (multi-ray glossy/metal from front, 1-ray
// matte character pixels from back) for zero mixed-ray divergence in ReflectRrChar.
[numthreads(8, 8, 1)] void ReflectRr(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  const uint char_rays = rays_and_frame & 15u, reach_code = (rays_and_frame >> 4) & 7u;
  const bool split = char_rays > 0 || reach_code > 0;
  bool trace_here = false, defer_multi = false, defer_single = false;
  SurfaceRays s = (SurfaceRays)0;
  float roughness = 1, nov = 1;
  float3 v = 0;
  if (all(id.xy < rect) && Worked()) {
    const uint idx = ReflectIndex(id.xy);
    if (!ReflectSurface(id.xy, s, roughness, v, nov)) {
      StoreSample(id.xy, 0);
      WorkBuf.Store(HitAt() + idx * 4, asuint(kNoHit));
    } else {
      const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
      const float4 gb_b = GBufferB.Load(int3(pixel, 0));
      const uint model = uint(round(saturate(gb_b.a) * 255)) & 15u;
      const float metallic = GameMetallic(gb_b.r, model);
      if (!TakesReflection(model)) {
        StoreSample(id.xy, 0);
        WorkBuf.Store(HitAt() + idx * 4, asuint(kNoHit));
      } else {
        bool defer = false;
        if (split && IsCharacterSurface(s.surface)) {
          defer = true;
          // The glossy and metal parts (their rays all the way, CharacterReach) apart from the matte ones.
          const bool multi = metallic > 0.25 || roughness < 0.5;
          defer_multi = multi;
          defer_single = !multi;
        }
        trace_here = !defer;
      }
    }
  }
  if (split) {
    const uint m_lanes = WaveActiveCountBits(defer_multi), m_before = WavePrefixCountBits(defer_multi);
    uint m_base = 0;
    if (WaveIsFirstLane() && m_lanes > 0) WorkBuf.InterlockedAdd(kCountAt, m_lanes, m_base);
    m_base = WaveReadLaneFirst(m_base);
    if (defer_multi) WorkBuf.Store(kListAt + (m_base + m_before) * 4, id.x | (id.y << 16));
    const uint s_lanes = WaveActiveCountBits(defer_single), s_before = WavePrefixCountBits(defer_single);
    uint s_base = 0;
    if (WaveIsFirstLane() && s_lanes > 0) WorkBuf.InterlockedAdd(kCountAt + 8, s_lanes, s_base);
    s_base = WaveReadLaneFirst(s_base);
    if (defer_single) {
      const uint max_pixels = rect.x * rect.y;
      WorkBuf.Store(kListAt + (max_pixels - 1u - (s_base + s_before)) * 4, id.x | (id.y << 16));
    }
  }
  if (!trace_here) return;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint frame = rays_and_frame >> 16;
  const bool single_sky_out = SkyToComposite();
  uint model = 0;
  const float f0 = ReflectF0(id.xy, model);
  const float emissive_cap = ReflectEmissiveCap(alpha, model, false);
#if SHARED_GLOSSY
  // Both tiers estimate the same glossy transport. The additional budget buys
  // another independent VNDF direction, not another bounce on the first one.
  const uint mask = Characters() ? kStatic | kDynamic : kStatic;
  float hit;
  const float4 value = GlossySample(s, RaiseOfReflection(s, roughness, pixel.x * 0x8DA6B343u ^ pixel.y ^ rays_and_frame), pixel, frame, v, nov,
                                    f0, roughness, alpha, mask, hits, emissive_cap, single_sky_out, false, false, hit);
#else
  const float3 sky = BounceSky();
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 v_local = float3(dot(v, s.tangent), dot(v, s.bitangent), nov);
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x7E1Fu)));
  const float2 u = float2(Random(state), Random(state));
  const float3 h_local = SampleGgxVndf(v_local, alpha, u);
  const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
  const float voh = dot(v, h);
  const float3 l = 2 * voh * h - v;
  const float nol = dot(s.normal, l);
  float4 value = 0;
  float hit = kNoHit;
  if (nol > 0) {
    const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
    value.w = w;
    if (dot(l, s.geometric) > 0) {
      float first_t;
      float3 first_normal;
      float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                               Characters() ? 0xFFu : kStatic, !single_sky_out, 0, 0, false, emissive_cap);
      if (first_t >= 0 || !single_sky_out) rad = ThroughMist(ray_origin, l, MistWay(first_t, 0), rad, state);
      value.rgb = w * rad;
      if (single_sky_out && first_t < 0) value.w = -w;
      if (first_t >= 0) hit = first_t;
    } else {
      hit = 0;  // below geometric surface: self-occluded at t = 0
    }
  }
#endif
  StoreSample(id.xy, value);
  WorkBuf.Store(HitAt() + ReflectIndex(id.xy) * 4, asuint(hit));
}

#elif REFLECT_RR_CHAR


[numthreads(64, 1, 1)] void ReflectRrChar(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = (group.y * kRayGroupsWide + group.x) * 64 + lane;
  const uint max_pixels = ReflectPixels();
  const uint c_multi = min(WorkBuf.Load(kCountAt), max_pixels);
  const uint c_single = WorkBuf.Load(kCountAt + 8);
  if (i >= min(c_multi + c_single, max_pixels)) return;
  const bool is_multi = i < c_multi;
  const uint slot = is_multi ? i : (max_pixels - 1u - (i - c_multi));
  const uint packed = WorkBuf.Load(kListAt + slot * 4);
  const uint2 offset = uint2(packed & 0x7FFFu, packed >> 16);
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(offset, s, roughness, v, nov)) return;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const uint frame = rays_and_frame >> 16;
  const uint char_rays = rays_and_frame & 15u, reach_code = (rays_and_frame >> 4) & 7u;
  const uint rays = is_multi ? max(char_rays, 1u) : 1u;
#if SHARED_GLOSSY
  uint model;
  const float f0 = ReflectF0(offset, model);
  const bool moving = (packed & 0x8000u) == 0;
  const float cap = ReflectEmissiveCap(alpha, model, moving);
  const uint mask = Characters() ? kStatic | kDynamic : kStatic;
  float hit;
  float4 value = GlossySample(s, RaiseOfReflection(s, roughness, pixel.x * 0x8DA6B343u ^ pixel.y ^ rays_and_frame), pixel, frame, v, nov, f0, roughness, alpha,
                              mask, moving ? rays : hits, cap, SkyToComposite(), false, false, hit);
  value = all(isfinite(value)) ? clamp(value, -60000, 60000) : 0;
  const uint idx = ReflectIndex(offset);
  const uint2 sample = uint2(f32tof16(value.x) | (f32tof16(value.y) << 16),
                             f32tof16(value.z) | (f32tof16(value.w) << 16));
  WorkBuf.Store2(FrameAt() + idx * 8, sample);
  const bool held = is_multi && model != kGameEye;
  if (held) WorkBuf.Store2(TracedAt() + idx * 8, sample);
  WorkBuf.Store(HitAt() + idx * 4, asuint(hit) | (held ? 0x80000000u : 0u));
#else
  const float reach = CharacterReach(reach_code, is_multi);
  // Build 57 (glossy_form 0, session 89): the glossy and metal parts all the way while their surface holds still (Ray
  // Reconstruction keeps its history there: the sword's glints, build 56), build 55's form as it moves on its own (the
  // sword swinging as Cloud runs, where the traced rays' long-tailed noise showed as crumpled foil: the reach, the
  // cascades past it, hit distance 0), the two blended by its motion held (HeldMotion, build 58).
  const uint form = GlossyForm();
  float moving = 0;
  if (is_multi && reach_code > 0 && (form == 0 || form == 3)) moving = HeldMotion(offset, s.surface, frame);
  const float moving_reach = reach_code > 0 ? 25.0 * float(1u << (reach_code - 1)) : 0;
  const bool single_sky_out = SkyToComposite() && rays == 1 && reach == 0 && moving == 0;
  const float3 sky = BounceSky();
  uint model = 0;
  const float f0 = ReflectF0(offset, model);
  const float emissive_cap = ReflectEmissiveCap(alpha, model, true);
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 v_local = float3(dot(v, s.tangent), dot(v, s.bitangent), nov);
  float3 sum_rgb = 0;
  float sum_w = 0, hit_sum = 0, hit_w = 0;
  bool single_missed_sky = false;
  // When a glossy/metallic character part is actively moving (running/turning), blend smoothly into the noise-free
  // DDGI cascade irradiance along the specular dominant direction (same as Along) instead of tracing noisy short-reach
  // GGX rays that produce crumpled-foil streaks on Cloud's sword under weak DLSS-RR history.
  float3 smooth_far = 0;
  if (moving > 0) smooth_far = LobeFarField(s, v, alpha);
  [loop] for (uint r = 0; r < rays; ++r) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^
                      Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ (0x7E1Fu + r * 0x9E3779B9u))));
    const float2 u = float2(Random(state), Random(state));
    const float3 h_local = SampleGgxVndf(v_local, alpha, u);
    const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
    const float voh = dot(v, h);
    const float3 l = 2 * voh * h - v;
    const float nol = dot(s.normal, l);
    if (nol > 0) {
      const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
      sum_w += w;
      if (moving >= 1) {
        sum_rgb += w * smooth_far;
        hit_w += w;
      } else if (dot(l, s.geometric) > 0) {
        float first_t = -1;
        float3 first_normal;
        float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                                 Characters() ? 0xFFu : kStatic, !single_sky_out, reach, 0, is_multi, emissive_cap);
        if (first_t >= 0 || !single_sky_out) rad = ThroughMist(ray_origin, l, MistWay(first_t, reach), rad, state);
        if (moving > 0) rad = lerp(rad, smooth_far, moving);
        sum_rgb += w * rad;
        if (single_sky_out && first_t < 0) single_missed_sky = true;
        if (first_t >= 0) {
          hit_sum += w * first_t;
          hit_w += w;
        }
      } else {
        hit_w += w;
      }
    }
  }
  float hit = kNoHit;
  if (reach > 0 || moving >= 0.5)
    hit = 0;
  else if (hit_w > 0)
    hit = hit_sum / hit_w;
  const float inv = 1.0 / float(rays);
  float4 value = float4(sum_rgb * inv, sum_w * inv);
  if (single_missed_sky) value.w = -value.w;
  // glossy_form 3: the glossy and metal parts white where they take build 55's form at all (their motion held; their
  // reflection the sky's level), black where they are traced all the way.
  if (form == 3 && is_multi) value.rgb = value.w * moving * max(max(sky.x, sky.y), sky.z);
  StoreSample(offset, value);
  WorkBuf.Store(HitAt() + ReflectIndex(offset) * 4, asuint(hit));
#endif
}

#endif
