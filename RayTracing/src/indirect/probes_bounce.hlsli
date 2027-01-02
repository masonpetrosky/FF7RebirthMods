// SPDX-License-Identifier: MIT
// Included by probes.hlsl for BOUNCE_CLEAR || BOUNCE_BEGIN || BOUNCE_LIST || BOUNCE_UPDATE || BOUNCE_EMISSIVE.

// The bounce cache's passes (bounce_cache.hlsli; probes.cpp, RecordBounceCache / RecordBounceEmissive).
#if BOUNCE_CLEAR

// Every slot free and its light + emissive 0 (the buffer's first use).
[numthreads(64, 1, 1)] void BounceClear(uint id : SV_DispatchThreadID) {
  if (id >= kBounceSlots) return;
  if (id < kDaylightCells) {
    const uint at = kDaylightAt + id * kDaylightStride;
    State.Store4(at, 0);
    State.Store4(at + 16, 0);
  }
  if (id < kHairGuideCells) {
    const uint at = kHairGuideAt + id * kHairGuideStride;
    [unroll] for (uint j = 0; j < kHairGuideStride; j += 16) State.Store4(at + j, 0);
  }
  if (id < kHairGuideCells * 64u) {
    const uint at = kHairLightAt + (id / 64u) * kHairLightStride + kHairLightNext + (id % 64u) * 32;
    State.Store4(at, 0);
    State.Store4(at + 16, 0);
  }
  State.Store(kPointHeadsAt + id * 4, 0);
  State.Store(kBounceKeysAt + id * 4, 0);
  State.Store(kBounceAskedAt + id * 4, 0);
  State.Store2(kBounceLightAt + id * 8, uint2(0, 0));
  State.Store2(kBounceNextAt + id * 8, uint2(0, 0));
  State.Store2(kBounceWatchAt + id * 12, 0);
  State.Store2(kBounceEmissiveAt + id * 8, uint2(0, 0));
  // A cleared cache has seen no shot. Zero is a valid shot both at startup and after the 8-bit counter wraps.
  if (id == 0) State.Store4(kBounceCountAt, uint4(0, 0, ~0u, 0));
  if (id >= kMovingSlots) return;
  State.Store(kMovingKeysAt + id * 4, 0);
  State.Store(kMovingAskedAt + id * 4, 0);
  State.Store2(kMovingLightAt + id * 8, uint2(0, 0));
}

#elif BOUNCE_BEGIN

// The list's count cleared; the cache's clock on by a frame where our scene fits the view (build 62: in the pause menu
// it stands still, so no cell ages there), and whether that frame is the first of another shot; the frame's health block
// stamped and cleared (probes_common.hlsli).
[numthreads(1, 1, 1)] void BounceBegin() {
  State.Store(kBounceCountAt, 0);
  State.Store2(kMovingCountAt, uint2(0, 0));  // listed, lit before the pixel passes
  if (ProbesWork()) {
    const uint shots = responsive >> kShotShift;
    State.Store(kBounceAnewAt, State.Load(kBounceShotAt) != shots ? 1 : 0);
    State.Store(kBounceShotAt, shots);
    State.Store(kBounceClockAt, State.Load(kBounceClockAt) + 1);
  }
  State.Store4(kHealthAt, uint4(0x10000u | BounceFrame(), 0, 0, 0));
  [unroll] for (uint at = 16; at < kHealthFields * 4; at += 16) State.Store4(kHealthAt + at, uint4(0, 0, 0, 0));
}

#elif BOUNCE_LIST

#include "indirect/bounce_watch.hlsli"

// One group per hair tile. Publish eight bins per lane, then one subtotal
// per eight lanes. All three levels describe exactly the same frame.
groupshared uint hair_sums[64];

void PublishHairLight(uint at, uint lane) {
  const bool cut = State.Load(kBounceAnewAt) != 0;
  const uint next = at + kHairLightNext + lane * 32;
  const uint4 a = cut ? 0 : State.Load4(next);
  const uint4 b = cut ? 0 : State.Load4(next + 16);
  State.Store4(next, 0);
  State.Store4(next + 16, 0);
  State.Store4(at + kHairLightBins + lane * 32, a);
  State.Store4(at + kHairLightBins + lane * 32 + 16, b);
  const uint4 c = a + b;
  const uint sum = c.x + c.y + c.z + c.w;
  State.Store(at + 32 + lane * 4, sum);
  hair_sums[lane] = sum;
  GroupMemoryBarrierWithGroupSync();
  if (lane < 8) {
    uint total = 0;
    [unroll] for (uint j = 0; j < 8; ++j) total += hair_sums[lane * 8 + j];
    State.Store(at + lane * 4, total);
  }
}

// Each slot: its last update taken as its light and the slot listed for this frame's where a ray asked for it in
// kBounceKeepFrames of the cache's clock; kept as it is, unlisted, until kBounceForgetFrames, and freed (with its
// light) after. In the first frame of another shot the light goes of every cell that the lamps it changed can reach (by
// the widest cascade's cells; what glows there stays). Where our scene does not fit the view, nothing (build 62: an
// update's rays would meet what the game shows there, the pause menu's stage; build 61's rule, the game's frame count,
// kept for the tests, ran it there too).
[numthreads(64, 1, 1)] void BounceList(uint id : SV_DispatchThreadID, uint group : SV_GroupID, uint lane : SV_GroupIndex) {
  if (group < kHairGuideCells) PublishHairLight(kHairLightAt + group * kHairLightStride, lane);
  // Last frame's open directions, grouped in four bands of four rows.
  if (id < kHairGuideCells) {
    const uint at = kHairGuideAt + id * kHairGuideStride;
    const bool cut = State.Load(kBounceAnewAt) != 0;
    uint4 prefix = 0;
    uint sum = 0;
    [unroll] for (uint j = 0; j < 4u; ++j) {
      const uint4 bins = cut ? 0 : State.Load4(at + 80 + j * 16);
      State.Store4(at + 16 + j * 16, bins);
      State.Store4(at + 80 + j * 16, 0);
      const uint4 n = countbits(bins);
      sum += n.x + n.y + n.z + n.w;
      prefix[j] = sum;
    }
    State.Store4(at, prefix);
  }
  // Publish last frame's directions before the pixel passes. Discard them at a cut.
  if (id < kDaylightCells) {
    const uint at = kDaylightAt + id * kDaylightStride;
    uint4 directions = State.Load4(at + 16);
    if (State.Load(kBounceAnewAt) != 0) directions = 0;
    State.Store4(at, directions);
    State.Store4(at + 16, 0);
  }
  if (id < kMovingSlots) {
    State.Store(kPointHeadsAt + (kBounceSlots + id) * 4, 0);
    // Retire old owners here, before any ray can claim the slot. A newly
    // published key must never be evicted using its predecessor's timestamp.
    const uint last = State.Load(kMovingAskedAt + id * 4) >> 16;
    if (((BounceClock() - last) & 0xFFFFu) > kMovingKeep || (BounceClock() == 0 && last == 0)) {
      State.Store(kMovingKeysAt + id * 4, 0);
      State.Store(kMovingAskedAt + id * 4, BounceClock() == 0 ? 0xFFFF0000u : 0);
      State.Store2(kMovingLightAt + id * 8, 0);
    }
    State.Store2(kMovingSnapshotAt + id * 8, State.Load2(kMovingLightAt + id * 8));
  }
  bool complete = true;
  if (id < kBounceSlots) {
    uint unused;
    complete = ResolvePoint(id, kBouncePointsAt + id * 16, unused);
    State.Store(kPointRanksAt + id * 4, 0);
  }
  bool live = false;
  const bool work = ProbesWork() || (bounce_flags & kBounceAgeByFrame) != 0;
  if ((work || !complete) && id < kBounceSlots && State.Load(kBounceKeysAt + id * 4) != 0) {
    const uint idle = (BounceClock() - State.Load(kBounceAskedAt + id * 4)) & 0xFFFFu;
    if (!complete || idle > ((bounce_flags & kBounceForgetSoon) != 0 ? kBounceKeepFrames : kBounceForgetFrames)) {
      State.Store(kBounceKeysAt + id * 4, 0);
      State.Store2(kBounceLightAt + id * 8, uint2(0, 0));
      State.Store2(kBounceNextAt + id * 8, uint2(0, 0));
      State.Store2(kBounceWatchAt + id * 12, 0);
      State.Store2(kBounceEmissiveAt + id * 8, uint2(0, 0));
    } else {
      live = idle <= kBounceKeepFrames;
      if (idle == kWatchAsleep) BounceTell(id);
      const Cascade wide = cascades[kCascades - 1];
      if (State.Load(kBounceAnewAt) != 0 &&
          InPart(wide, int3(floor(asfloat(State.Load3(kBouncePointsAt + id * 16)) / wide.spacing)))) {
        State.Store2(kBounceLightAt + id * 8, uint2(0, 0));
        State.Store2(kBounceNextAt + id * 8, uint2(0, 0));
        State.Store2(kBounceWatchAt + id * 12, 0);
      } else if (live) {
        State.Store2(kBounceLightAt + id * 8, State.Load2(kBounceNextAt + id * 8));
      }
    }
  }
  const uint lanes = WaveActiveCountBits(live), before = WavePrefixCountBits(live);
  uint base = 0;
  if (WaveIsFirstLane() && lanes > 0) State.InterlockedAdd(kBounceCountAt, lanes, base);
  base = WaveReadLaneFirst(base);
  if (live) State.Store(kBounceListAt + (base + before) * 4, id);
}

#elif BOUNCE_UPDATE

#include "indirect/bounce_watch.hlsli"

// A listed cell's ray: from its point over its normal's hemisphere by the cosine, one traced hit with the sun, the
// lamps and the cache's light there (this frame's lookups read the light BounceList took, never what this pass
// writes); its light at that hit is an estimate of the cell's light (the cosine-weighted
// mean radiance arriving: irradiance over pi, the cascades' `bounced`), mixed into the cell's next light. A new
// cell's first light is visible to pixels via kBounceNextAt after the barrier. Where a cut had
// it begin again, several rays: a second's worth of a mean is gone, and the pixels round a cell share its noise.
[numthreads(64, 1, 1)] void BounceUpdate(uint id : SV_DispatchThreadID) {
  if (id >= State.Load(kBounceCountAt) || Fit.Load(0) != 0) return;
  const uint slot = State.Load(kBounceListAt + id * 4);
  const uint4 p = State.Load4(kBouncePointsAt + slot * 16);
  const float3 normal = BounceUnoct(p.w);
  const float3 at = asfloat(p.xyz) + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;  // translated world
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float bias = normal_bias + normal_scale * length(at - camera);
  // A collision can change the physical slot without changing the sampled cell.
  const uint key = State.Load(kBounceKeysAt + slot * 4);
  uint state = Hash(key * 0x9E3779B9u ^ Hash(BounceFrame() * 0x85EBCA6Bu ^ 0xB0C3u));
  float3 t, b;
  Basis(normal, t, b);
  float first_t;
  float3 first_normal;
  const float3 bounce_origin = WallSafeOrigin(at, normal, bias);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float before_free;
  const float4 before = BounceUnpack(State.Load2(kBounceLightAt + slot * 8), before_free);
  const uint3 raw = State.Load3(kBounceWatchAt + slot * 12);
  BounceWatch watch = BounceWatchOf(raw);
  // A point beside a window can light every shadowed hit sharing this cell. At the first update
  // take the mean over the cell's actual hits. A lone hit, stale samples or a possible overflow
  // leave the update's own shadow ray in place.
  const bool measured = !(before.w > 0) && raw.y > 1 && raw.y <= ~0u / kFacingScale &&
                        raw.x <= raw.y * kFacingScale && State.Load(kBounceAnewAt) == 0 &&
                        ((BounceClock() - State.Load(kBounceAskedAt + slot * 4)) & 0xFFFFu) == 1u;
  if (!(before.w > 0)) watch.n = 0;
  const uint samples = before.w > 0 || State.Load(kBounceAnewAt) == 0 ? 1 : kBounceAnewSamples;
  float3 estimate = 0, direct, lamps, bounced;
  float free = 0;  // what is not the day's
  [loop] for (uint i = 0; i < samples; ++i) {
    const float u = Random(state), v = 2 * kPi * Random(state);
    const float3 direction = normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * normal);
    // Direct incoming irradiance (sun + lamps, / pi) at this cell's thin-wall-safe surface origin, plus multi-bounce
    // irradiance arriving over the cosine hemisphere (reading SHaRC at its hit -> full infinite-bounce rendering eq.).
    if (measured) {
      direct = BounceSun() * (float(raw.x) / (kPi * kFacingScale * raw.y));
    } else {
      direct = SunToward(normal);
      if (any(direct > 0) && !SunSeen(bounce_origin, normal, 0.0, kStatic)) direct = 0;
    }
    // The lamps' light at the cell's point, their shadow rays from the lifted origin (WallSafeOrigin lifts along the
    // normal alone). Taken at the lifted origin, 2 cm and more nearer a lamp over the surface, the deck's light was over
    // the reference by the lamps' falloff (session 114: +5% at the median tile, +18% at the 90th; +3% and +12% taken
    // here).
    const float lift = dot(bounce_origin - at, normal);
    lamps = LampsOverPiStochastic(at, normal, lift, kStatic, pre, state);
    if (DayPart() != 0) {  // (a test's picture)
      direct *= DayKeeps(1, 1);
      lamps *= DayKeeps(0, 1);
    }
    direct += lamps;
    free += Luminance(lamps);
    bounced = 0;
    if ((probe_flags & kOneBounce) == 0) {
      bounced = GatherRayAt(bounce_origin, 0, direction, 1, BounceSky(), state, first_t, first_normal, kStatic, true, 0.0,
                            0u, false, 30.0);
      free += g_gathered_free * DayKeeps(0, 1);
    }
    estimate += direct + bounced;
  }
  estimate /= samples;
  free /= samples;
  const bool told = (responsive & kCellsTold) != 0 || (g_lamp_marks & FF7RT_LAMP_TELLS) != 0;
  const float share = BounceShare(watch, Luminance(before.rgb), Luminance(estimate), samples, told);
  const float3 light = clamp(lerp(before.rgb, estimate, share), 0, 60000);
  const float whole = Luminance(light);
  free = lerp(before_free * Luminance(before.rgb), free, share) / max(whole, 1e-9);
  const bool sound = all(isfinite(light)) && isfinite(free);
  const uint2 packed = BouncePack(float4(sound ? light : before.rgb, watch.n), sound ? saturate(free) : before_free, Random(state));
  HealthCount(kHealthCells, true);
  HealthCount(kHealthTold, watch.told != 0);
  HealthCount(kHealthFound, watch.told == 0 && watch.found);
  HealthCount(kHealthUnfinite, !all(isfinite(estimate)));
  HealthCount(kHealthCellsJumped, before.w > 0 && Luminance(light) > 8 * Luminance(before.rgb) + 1);
  HealthMost(kHealthCellMost, Luminance(light));
  HealthMost(kHealthDirectMost, Luminance(direct));
  HealthMost(kHealthLampsMost, Luminance(lamps));
  HealthMost(kHealthBouncedMost, Luminance(bounced));
  State.Store2(kBounceNextAt + slot * 8, packed);
  if (sound) State.Store3(kBounceWatchAt + slot * 12, BounceWatchCode(watch, Random(state)));
}

#elif BOUNCE_EMISSIVE

// Phase 2: zero-cost screen-to-world emissive GI injection. Runs at quarter resolution (rotating 4x4 sub-pixel each
// frame) right before DirectLightPT when EnvironmentIrradianceB (bound to OutTextureColor UAV) holds pure base-pass
// emissive. Splats static glowing surfaces (neon signs, floor puck lights, Mako, bar signs, lanterns) directly into
// SHaRC's kBounceEmissiveAt, and decays dark pixels on existing emissive cells for energy-conserving area averaging
// and instant turn-off response while keeping off-screen/behind-camera neon alive in the cache.
[numthreads(8, 8, 1)] void BounceInjectEmissive(uint3 id : SV_DispatchThreadID) {
  if (!ProbesWork() || !BounceCacheOn() || !(pre_exposure > 0.0)) return;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint f = BounceFrame();
  const uint2 coord = id.xy * 4u + uint2(f & 3u, (f >> 2) & 3u);
  if (coord.x >= rect_size.x || coord.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + coord;
  uint sc_w, sc_h;
  EnvironmentIrradianceB.GetDimensions(sc_w, sc_h);
  if (pixel.x >= sc_w || pixel.y >= sc_h) return;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0.0)) return;
  // Skip moving characters/weapons when Velocity is bound so moving Materia/glow never stamps trails into the world.
  if ((rays_and_frame & 1u) != 0 && Velocity.Load(int3(pixel, 0)).x != 0.0) return;
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u;
  if (model == kHair) return;
  const float3 raw = EnvironmentIrradianceB[pixel].rgb;
  if (!all(isfinite(raw))) return;
  float3 em = max(raw, 0.0) / pre_exposure;
  const float em_lum = dot(em, float3(0.2126, 0.7152, 0.0722));

  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 cam = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 to_cam = cam - surface;
  const float dist = length(to_cam);
  const float3 to_cam_dir = to_cam / max(dist, 1e-3);
  const float3 n_raw = GBufferA.Load(int3(pixel, 0)).xyz * 2.0 - 1.0;
  float3 normal;
  if (model == 0u || dot(n_raw, n_raw) < 0.04) {
    // Unlit neon signs, Mako pools, and LED strips have no lit GBufferA normal: reconstruct from depth.
    normal = GeometricNormal(int2(pixel), device_z, surface, to_cam_dir, to_cam);
  } else {
    normal = SeenNormal(normalize(n_raw), to_cam_dir);
  }
  const float3 world = OverOurs(int2(pixel), surface, normal) - pre;  // (where our scene's rays will meet it)
  uint bucket;
  const uint key = BounceKey(world, normal, dist, float2(0.5, 0.5), bucket);

  const uint cur_tag = 0x8000u | (f & 0x7FFFu);
  HealthCount(kHealthVisited, true);
  HealthCount(kHealthInjected, em_lum > 0.15);
  HealthCount(kHealthInjectedCapped, em_lum > 80.0);
  HealthMost(kHealthEmissionMost, em_lum);
  if (em_lum > 0.15) {
    // Skip standing-still dynamic characters/props (only ~0.2-0.4% of pixels reach here); their emissive is already
    // tracked per-section by SampleEmissiveUavCS so glowing Materia/weapons never stamp ghost glow into static world cells.
    if (DynamicSurfaceKind(surface) != 0u) return;
    if (em_lum > 80.0) em *= 80.0 / em_lum;
    bool found;
    const uint slot = BounceSlot(bucket, key, world, normal, found);
    if (slot == ~0u) return;
    const uint clock = BounceClock();
    if (State.Load(kBounceAskedAt + slot * 4) != clock) State.Store(kBounceAskedAt + slot * 4, clock);
    const uint2 prev_raw = State.Load2(kBounceEmissiveAt + slot * 8);
    const uint prev_tag = prev_raw.y >> 16;
    const float3 prev_rgb = prev_tag != 0u ? float3(f16tof32(prev_raw.x), f16tof32(prev_raw.x >> 16), f16tof32(prev_raw.y)) : 0;
    // Energy-conserving exponential area average (never max-inflating 2 cm bulbs into 16 cm 400-nit light blocks).
    const float3 next_em = prev_tag == 0u ? em * 0.25 : lerp(prev_rgb, em, 0.20);
    State.Store2(kBounceEmissiveAt + slot * 8, BouncePackEmissive(all(isfinite(next_em)) ? next_em : prev_rgb, cur_tag));
  } else {
    // Non-emissive pixel: lookup-only (never claim new slots). Gently average dark border pixels in so tiny bulbs stay
    // energy-conserving while large neon/Mako surfaces stay vivid and shut-off lights fade cleanly to zero.
    const uint first = bucket * kBounceWays;
    const uint4 a = State.Load4(kBounceKeysAt + first * 4), b = State.Load4(kBounceKeysAt + first * 4 + 16);
    uint slot = ~0u;
    [unroll] for (uint i = 0; i < 4; ++i) {
      if (a[i] == key) slot = first + i;
      if (b[i] == key) slot = first + 4 + i;
    }
    if (slot == ~0u) return;
    const uint2 prev_raw = State.Load2(kBounceEmissiveAt + slot * 8);
    const uint prev_tag = prev_raw.y >> 16;
    if (prev_tag == 0u) return;
    const float3 prev_rgb = float3(f16tof32(prev_raw.x), f16tof32(prev_raw.x >> 16), f16tof32(prev_raw.y));
    const uint age = (f - (prev_tag & 0x7FFFu)) & 0x7FFFu;
    const float decay = (age >= 2u && age < 0x4000u) ? 0.75 : 0.90;
    const float3 next_em = prev_rgb * decay;
    if (dot(next_em, float3(0.2126, 0.7152, 0.0722)) < 0.05) {
      State.Store2(kBounceEmissiveAt + slot * 8, uint2(0, 0));
    } else {
      State.Store2(kBounceEmissiveAt + slot * 8, BouncePackEmissive(next_em, prev_tag));
    }
  }
}

#endif
