// SPDX-License-Identifier: MIT

// The path-traced form's glossy parts held (2026-12-09; the user's session: "sparkly noise on Cloud's sword"). Path
// tracing (path_indirect.hlsl, PathIndirectSpec) traces the characters' glossy and metal parts all the way at
// SampleGI's dispatch, where the game's motion vectors are not bound yet: build 56's form, which showed as crumpled
// foil while Cloud runs (session 89: rare bright rays, which Ray Reconstruction averages over its history on a part
// that holds still and cannot on one whose reflection turns every frame) and which builds 57-59 cured in the RR form
// (HeldMotion); the path-traced form had lost that. This pass gives it back, at the composite's dispatch before the
// resolve (reflections.cpp, RecordResolve, Settings::held): a thread a pixel of the view rect; where PathIndirectSpec
// marked the pixel a character's glossy part (its hit distance's sign), the part's motion held blends the pixel's
// sample (pre-normalized: R, and w 1 or -(2 + the share of its weight that reached the sky, which the composite
// fills)) into the mean kept for its surface (below), and from a hold of 0.5 its hit distance is 0 (Ray
// Reconstruction then follows the part's own motion vectors), as ReflectRrChar's.
// - The mean, not the cascades' light as in the RR form (LobeFarField): a cosine-wide average is not the lobe's, and
//   at the bar (capture 8760) it made Cloud's metal 2.4 times as bright as traced the moment he ran.
// - Over the neighbours on its surface (HeldMean) and over the frames (kHeldShare; the mean goes where the part's
//   surface goes, by the game's motion vectors as the hold itself). The neighbours alone are not enough: 81 of them
//   still leave a twentieth of the light coming and going in patches, which Ray Reconstruction with a short history
//   shows as it showed the foil (offline, its history reset every 2 frames: 0.029 of the light in patches traced,
//   0.028 with the neighbours' mean, 0.006 with the frames' too, 0.001 with the cascades' light).
// - For every marked pixel in every frame, moving or not: a part that starts to move has its mean, and the pass costs
//   the same before and after (a quarter of the neighbours a frame once the mean has settled, kHeldSettled).
// - The glossy light is long-tailed (the ship's hall: a third of it in rays over 4 times the mean, a fifteenth in rays
//   over 64 times), so a frame's three brightest rays count only up to a bound that grows with the rays the mean
//   holds (HeldMean: what a clipped mean's bias and variance balance at), and a mean of 16 frames trails a light that
//   changes within them, so it steps with the light's level where the neighbours' mean without those rays shows one
//   (HeldMean; a blade turned to a window was grey for eight frames beside its traced squares).
// GlossyForm 1 holds every such pixel, 2 none (all the way), 3 shows the hold: white where held, black where traced.
// The paired test in play (Settings::held_test): the hold is shown on one colour of squares only, kHeldSquares of
// them across the view (1: the squares whose column and row add up even, 2: the others, 3: none), and the rest stays
// traced all the way as with form 2, the means kept everywhere as ever. A film then holds both forms in every frame,
// on the same part in the same light (tools/film.py --squares), whatever the route. Plus 4: the means do not step
// with the light's level (the step's own test: the same film with and without, from the same place).
static const int kHeldReach = 4;              // the neighbours: 9 x 9 pixels in a mean's first frames,
static const int kHeldSettledReach = 8;       // then every other one of 17 x 17
static const float kHeldNormal = 0.9;         // on its surface: their normals within 26 degrees of the pixel's,
static const float kHeldPlane = 3;            // and within 3 cm and half a percent of the distance of its plane
static const float kHeldPlaneShare = 0.005;
static const float kHeldTail = 8;             // the rare bright rays: a ray counts up to this many times the mean
                                              // kept, times the square root of the rays in that mean,
static const float kHeldPass = 0.005;         // and this share of itself past that (a light that comes on)
static const float kHeldTrimFrom = 8;         // (the others' mean: where there are this many neighbours to go by)
static const float kHeldShare = 1.0 / 16;     // a frame's share of the mean kept, once it holds 16 frames,
static const float kHeldShareFast = 1.0 / 4;  // and up to this where its light trends (HeldShare):
static const float kHeldTrendShare = 1.0 / 4; // the trend, a mean over the last frames (about four) of the others'
static const float kHeldTrendSure = 1.134;    // departure from the one kept, in units of this many times their
static const float kHeldTrendLeast = 0.02;    // standard error (at least this share of their level): steady light
static const float kHeldTrendMost = 4;        // gives it a third of one at one standard deviation; one frame counts up
static const float kHeldTrendScale = 32;      // to 4 units (in the hold's word: its top byte, signed, x 32)
static const float kHeldSkyMax = 4.0;         // the most of the sky's share (a sample's weight) a mean keeps
static const float kHeldChange = 0.25;        // the light's level changed: the others' mean differs from the one kept
static const float kHeldChangeNoise = 3;      // by this share of it, and by this many times its own noise
static const float kHeldStepFrom = 40;        // (where there are this many neighbours: the three brightest few of them)
static const uint kHeldSettled = 4;           // frames in a mean before its pixel takes the wider quarter
static const uint kHeldSquares = 30;          // the paired test's squares across the view (128 pixels each at 3840)

// The mean of the traced samples (TracedAt) of the characters' glossy pixels round `offset` that lie on its surface:
// R, and the share of the weight that reached the sky. False where none holds a sample. `reach`, `step`: every
// `step`th column and row within `reach` pixels (2: this frame's quarter of them). `kept`: the luminance of the mean
// kept for the pixel (below 0: none), into which this mean goes with the share `frame_share`. `others`: the
// luminance of the neighbours' mean without the three brightest (below 0: too few neighbours), and `kept_others` the
// one kept (below 0: none to go by). `scale`, `rise`, `moved`: the step the mean kept takes with the light's level
// before this frame goes in (below): times `scale` plus `rise`; the others' mean kept plus `moved`.
bool HeldMean(uint2 offset, uint frame, int reach, int step, float kept, float kept_others, float frame_share,
              out float3 mean, out float sky_share, out float others, out float others_noise, out float moved,
              out float scale, out float3 rise) {
  const int2 rect = int2(RectSize()), rect_min = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const int2 pixel = rect_min + int2(offset);
  const float3 surface = SurfaceAt(pixel, Depth.Load(int3(pixel, 0)));
  const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  const float plane =
      kHeldPlane + kHeldPlaneShare * length(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  // The frame's quarter: every other column and row of the view rect, turning with the frame. The same pixels for
  // every thread, so neighbours' means share their rays (no grain of the means' own), and four frames take every ray.
  const int2 phase = step == 2 ? int2((offset.x ^ frame) & 1u, (offset.y ^ (frame >> 1)) & 1u) : int2(0, 0);
  float3 sum = 0, top0 = 0, top1 = 0, top2 = 0;  // the three brightest, by their luminance l0 >= l1 >= l2
  float l0 = -1, l1 = -1, l2 = -1, sky = 0, n = 0, squares = 0;
  [loop] for (int dy = -reach + phase.y; dy <= reach - phase.y; dy += step) {
    [loop] for (int dx = -reach + phase.x; dx <= reach - phase.x; dx += step) {
      const int2 q = int2(offset) + int2(dx, dy);
      if (any(q < 0) || any(q >= rect)) continue;
      const uint qi = uint(q.y * rect.x + q.x);
      if ((WorkBuf.Load(HitAt() + qi * 4) >> 31) == 0) continue;
      const int2 qp = rect_min + q;
      if (abs(dot(SurfaceAt(qp, Depth.Load(int3(qp, 0))) - surface, normal)) > plane) continue;
      if (dot(normalize(GBufferA.Load(int3(qp, 0)).xyz * 2 - 1), normal) < kHeldNormal) continue;
      const uint2 s2 = WorkBuf.Load2(TracedAt() + qi * 8);
      const float w = f16tof32(s2.y >> 16);
      if (w == 0) continue;  // no direction above its surface
      const float3 rgb = float3(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y));
      const float l = Luminance(rgb);
      sum += rgb;
      squares += l * l;
      sky += w <= -1.5 ? clamp(-(w + 2), 0, kHeldSkyMax) : 0;
      n += 1;
      if (l > l0) {
        top2 = top1, l2 = l1, top1 = top0, l1 = l0, top0 = rgb, l0 = l;
      } else if (l > l1) {
        top2 = top1, l2 = l1, top1 = rgb, l1 = l;
      } else if (l > l2) {
        top2 = rgb, l2 = l;
      }
    }
  }
  mean = 0;
  sky_share = 0;
  others = -1;
  others_noise = 0;
  moved = 0;
  scale = 1;
  rise = 0;
  if (n == 0) return false;
  sky_share = sky / n;
  const float3 rest = max(sum - top0 - top1 - top2, 0);
  const float level_others = n >= kHeldTrimFrom ? Luminance(rest) / (n - 3) : -1;
  // others_noise: the standard error of the others' mean, from their spread
  if (n >= kHeldStepFrom) {
    others = level_others;
    const float spread = max((squares - l0 * l0 - l1 * l1 - l2 * l2) / (n - 3) - others * others, 0);
    others_noise = sqrt(spread / (n - 3));
  }
  // The light's level. A mean over 16 frames trails a light that changes within them: a blade that turns to a window
  // reflects several times the light a quarter second on, and the paired squares film of 2026-12-09 showed the held
  // squares grey beside white traced ones for the eight frames after such a turn. The others' mean is the measure:
  // without the rare rays it keeps within a few percent of itself from frame to frame (40 to 80 rays, kHeldStepFrom:
  // on small facets it comes and goes with which rays are among the three), so where it leaves the one kept by more
  // than kHeldChange of that and kHeldChangeNoise times its own noise, the light changed, and the mean kept steps
  // with it, by the whole difference from twice that: the others' rise in their colour, or less their fall in its
  // own. The rare rays' light is left as it is: it is other sources' as often as not, the frames bring what it has
  // become, and a step by the two means' ratio overshot on the way up (a ratio kept in a darker place). The steps
  // are the same share of the difference up and down, in light, so that they undo each other (by the ratio, part of
  // the way, the steps down were the larger, and the running blade's means held 3% less light, the ledger). The
  // noise that the mean has averaged away stays averaged, which a mean started anew would not give (its first
  // frames are the neighbours alone: the patches of the pass's note above).
  if (others >= 0 && kept_others >= 0) {
    const float sure = max(max(kHeldChange * kept_others, kHeldChangeNoise * others_noise), 1e-12);
    const float differ = others - kept_others;
    moved = saturate(abs(differ) / sure - 1) * differ;
    if (moved > 0) {
      rise = rest * (moved / max(Luminance(rest), 1e-9));
    } else if (moved < 0 && kept > 0) {
      scale = saturate(1 + moved / kept);
    }
  }
  if (kept >= 0) kept = kept * scale + Luminance(rise);
  // The rare bright rays (a far lamp that one ray in thousands finds: a blotch over every pixel that counts the ray
  // in, which takes the mean's 16 frames to fade). The rays' light is long-tailed (the log's "Glossy light"; the
  // ship's hall of 2026-12-09: 37% of it in rays over 4 times their mean, 20% over 16 times, 7% over 64 times), so
  // a bound costs light: a clipped mean's best bound grows with the square root of the rays in the mean, n /
  // frame_share of them here (some 1,150 inside a part, where a ray then counts up to 270 times the mean and adds
  // a quarter to it at most; 16 on a lone pixel). In that hall the means so bounded hold 2.4% less light than
  // unbounded ones (at half the bound 3.7%), which hold what the rays do. Against the mean kept, or the others'
  // mean this frame where that is more (a light that comes on, a part that turns to a window: the others see it
  // too). Only the three brightest are held to it: more neighbours that bright in one frame are no rare rays.
  // This pass's first bound (the three brightest of a quarter of 9 x 9 neighbours at 4 times the others' mean)
  // took a lamp's or a window's light off the part wherever fewer than a fifth of the rays found it: the paired
  // squares film of 2026-12-09 showed the held squares of Cloud's blade dark beside the traced ones, whose light
  // those rays are.
  const float level = max(kept, level_others);
  if (level < 0) {
    mean = sum / n;
    return true;
  }
  const float bound = kHeldTail * sqrt(n / frame_share) * level;
  const float3 counted = saturate(bound / max(float3(l0, l1, l2), 1e-9) + kHeldPass);
  mean = (rest + top0 * counted.x + top1 * counted.y + top2 * counted.z) / n;
  return true;
}

// The hold's light into the frame's counts (kMotionLight; the log's "Glossy light", reflections.hpp, LightSums): a
// pixel's own traced sample by its luminance against the mean kept for it before this frame (bin 0: none kept yet;
// then up to 4 times it, 16, 64, 256, 1024, and more), the pixels and their light a bin; then the means' light after
// the frame and their change over it. Light pre-exposed, in 1/1024ths, a sample counting up to 1024.
static const uint kLightBins = 7;
uint LightCount(float l) { return uint(round(min(l * pre_exposure, 1024.0) * 1024.0)); }
void CountLight(bool known, float traced, float before, float after) {
  const float ratio = traced / max(before, 1e-12);
  const uint bin =
      !known ? 0 : ratio <= 4 ? 1 : ratio <= 16 ? 2 : ratio <= 64 ? 3 : ratio <= 256 ? 4 : ratio <= 1024 ? 5 : 6;
  const uint light = LightCount(traced);
  bool counted = false;
  [loop] while (!counted) {
    const uint first = WaveReadLaneFirst(bin);
    if (bin == first) {
      const uint n = WaveActiveCountBits(true), sum = WaveActiveSum(light);
      if (WaveIsFirstLane()) {
        WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + first * 2) * 4, n);
        WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + first * 2 + 1) * 4, sum);
      }
      counted = true;
    }
  }
  const uint kept = WaveActiveSum(LightCount(after));
  const uint change = WaveActiveSum(known ? LightCount(abs(after - before)) : 0u);
  if (WaveIsFirstLane()) {
    WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + kLightBins * 2) * 4, kept);
    WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + kLightBins * 2 + 1) * 4, change);
  }
}

// A frame's share of the mean kept with `frames` in it: their plain mean while it holds fewer than 1 / kHeldShare,
// then kHeldShare; where its light trends, more, up to kHeldShareFast (`trend`, the others' departure from the mean
// kept over the last frames: 1 at the level noise alone reaches a third of the time; the share x trend squared). A
// mean of 16 frames trails a light that changes within them: through a fast turn the blade's reflection came a
// quarter second late (session 111's paired squares film), the level's step above taking a departure of a quarter.
float HeldShare(uint frames, float trend) {
  const float t = abs(trend);
  return max(1.0 / (frames + 1), min(kHeldShareFast, kHeldShare * max(t * t, 1.0)));
}

[numthreads(8, 8, 1)] void ReflectHold(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !Worked()) return;
  const uint idx = ReflectIndex(id.xy);
  const uint form = GlossyForm(), frame = rays_and_frame >> 16, write = WriteParity();
  if ((WorkBuf.Load(HitAt() + idx * 4) >> 31) == 0 || form == 2) {
    // A frame that starts afresh (the form just switched: the game form's histories lie where the means do, and a
    // pixel's last hold of that form beside them) leaves no word here that the next frame could take for a mean's.
    if (Fresh()) WorkBuf.Store(HoldAt(write) + idx * 4, ((frame + 0x8000u) & 0xFFFFu) << 16);
    return;
  }
  const uint test = (rays_and_frame >> 12) & 3u;  // Settings::held_test's squares
  const bool follows = (rays_and_frame & 0x800u) == 0;  // (its bit 2: the level's step off)
  const bool trends = (rays_and_frame & 0x400u) == 0;   // (its bit 3: the share fixed, as before session 112)
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(id.xy, s, roughness, v, nov)) return;
  uint last_index;
  bool last_fresh;
  // In a frame that starts afresh (a camera cut's first: the add-on's, Settings::fresh) every part starts held, on
  // this frame's neighbours alone: Ray Reconstruction has no history of the traced rays to average yet either.
  const float held_motion = HeldMotion(id.xy, s.surface, frame, Fresh(), last_index, last_fresh);
  const float moving = form == 1 ? 1 : held_motion;
  // The mean kept where the part's surface was last frame (a pixel whose hold's word is fresh has a fresh mean beside
  // it: R, and in the last 16 bits the frames in it and the sky's share), and this frame's neighbours into it: their
  // plain mean while it holds fewer than 1 / kHeldShare frames.
  float3 held = 0;
  float held_sky = 0, held_others = 0, trend = 0;
  uint frames = 0, others_frames = 0;
  if (last_fresh) {
    const uint3 k3 = WorkBuf.Load3(HeldAt(write ^ 1u) + last_index * 12);
    held = float3(f16tof32(k3.x), f16tof32(k3.x >> 16), f16tof32(k3.y));
    held_sky = ((k3.y >> 16) & 0xFFu) * (kHeldSkyMax / 255.0);
    frames = k3.y >> 24;
    held_others = f16tof32(k3.z);
    others_frames = (k3.z >> 16) & 0xFFu;
    trend = trends ? float(int(k3.z) >> 24) / kHeldTrendScale : 0;
  }
  float3 now, rise;
  float now_sky, now_others, others_noise, moved, scale;
  const float before = frames > 0 ? Luminance(held) : -1;
  const bool settled = frames >= kHeldSettled;
  const float share = HeldShare(frames, trend);
  const bool kept_others = settled && others_frames >= kHeldSettled;
  if (HeldMean(id.xy, frame, settled ? kHeldSettledReach : kHeldReach, settled ? 2 : 1, before,
               follows && kept_others ? held_others : -1, share, now, now_sky, now_others, others_noise, moved,
               scale, rise)) {
    // The trend, from this frame's others against the mean of them kept (for the next frame's share).
    if (trends && kept_others && now_others >= 0 && held_others > 0) {
      const float sure = max(kHeldTrendSure * others_noise, kHeldTrendLeast * held_others);
      trend = lerp(trend, clamp((now_others - held_others) / sure, -kHeldTrendMost, kHeldTrendMost), kHeldTrendShare);
    } else {
      trend = 0;
    }
    held = lerp(held * scale + rise, now, share);
    held_sky = lerp(held_sky, now_sky, share);
    frames = min(frames + 1, 255u);
    // The others' mean kept: the same frames' as the mean's while the neighbours are enough to give one.
    if (now_others < 0) {
      others_frames = 0;
    } else {
      held_others = others_frames == 0
                        ? now_others
                        : lerp(held_others + moved, now_others, max(share, 1.0 / (others_frames + 1)));
      others_frames = min(others_frames + 1, 255u);
    }
  }
  WorkBuf.Store3(HeldAt(write) + idx * 12,
                 uint3(f32tof16(min(held.r, 60000)) | (f32tof16(min(held.g, 60000)) << 16),
                       f32tof16(min(held.b, 60000)) | (uint(round(saturate(held_sky / kHeldSkyMax) * 255)) << 16) |
                           (frames << 24),
                       f32tof16(clamp(held_others, 0, 60000)) | (others_frames << 16) |
                           (uint(clamp(int(round(trend * kHeldTrendScale)), -128, 127)) << 24)));
  const uint2 s2 = WorkBuf.Load2(TracedAt() + idx * 8);
  const float3 traced = float3(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y));
  const float w = f16tof32(s2.y >> 16);
  if (w != 0) CountLight(before >= 0, Luminance(traced), before, Luminance(held));
  if (form == 3) {
    const float3 sky = BounceSky();
    StoreSample(id.xy, float4((moving * max(max(sky.x, sky.y), sky.z)).xxx, 1));
    return;
  }
  if (!(moving > 0) || frames == 0) return;  // (no sample round it yet: the pixel keeps its own)
  if (test != 0) {
    const uint2 square = id.xy * kHeldSquares / rect.x;
    if (((square.x ^ square.y) & 1u) != test - 1u) return;
  }
  const float traced_sky = w <= -1.5 ? clamp(-(w + 2), 0, kHeldSkyMax) : 0;
  const float sky_share = lerp(traced_sky, held_sky, moving);
  StoreSample(id.xy, float4(lerp(traced, held, moving), sky_share > 0 ? -(2 + sky_share) : 1));
  // 0 cm, its mark kept: the neighbours' threads still count this pixel in.
  if (moving >= 0.5) WorkBuf.Store(HitAt() + idx * 4, 0x80000000u);
}
