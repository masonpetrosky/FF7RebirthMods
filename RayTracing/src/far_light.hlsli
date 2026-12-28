// The light from afar on a character's pixel: what falls on the surface, and what it mirrors of it (docs/recon.md, "The
// light round a character").
//
// A character's few diffuse rays end after a metre, and what lies past that the probes know. They know it as the light
// on a surface, the mean over the half sphere before it. A pixel that takes the mean of that over its own rays has it
// blurred twice: a light from one side loses a third of its strength there, and the finer modelling three quarters, so
// that faces and fur came out flat. And no highlight is left of a window at all: leather, skin and hair were as matt as
// chalk.
//
// So the rays only tell which ways are open. In the middle of those the probes are asked once for what falls on a
// surface that faces as the pixel does, and for the light's shape, which gives what its lobe or its strand mirrors
// (light_shape.hlsli): with no noise where nothing stands near, and cheaper than a lookup at the end of every ray. Past
// a wall or an arm it is as much of that as the open rays stand for, each ray counting for the light that comes its
// way. (Against brute force, a spot or a sky and four rays: beside a wall 0.08 of the light's mean off, as before
// 0.24; an arm somewhere 0.13 and 0.21.)
//
// Include after probes_common.hlsli with FAR_LIGHT (ShapeAt).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_FAR_LIGHT_HLSLI
#define FF7RT_FAR_LIGHT_HLSLI

// A character's rays for the light round it: from close by, and hair's about the normal across the strand that faces the
// eye, as the game samples its own light, but none into the head (docs/recon.md, "Hair under our lights"). At a head's
// edge that normal lies along it, and half of them ended in the hair behind the strand, nearly black; those are mirrored
// out of it.
SurfaceRays CharacterRays(SurfaceRays s, uint2 pixel, float normal_bias, float normal_scale) {
  if (s.hair) s.geometric = normalize(GBufferD.Load(int3(pixel, 0)).xyz * 2 - 1);
  return FromCloseBy(s, normal_bias, normal_scale);
}
// What is left of a strand's own hair or fur on their way lets them on whole, this many cm (GatherRaySharcFast's
// `own_hair`): the game's colour for hair is that of the whole head of it, with all the light that goes about in there,
// and how deep a strand lies in it is painted on it (G-buffer C's alpha).
static const float kOwnHair = 20.0;

// A pixel's rays, 32 at the most: how many, which of them met nothing within their reach, and the sum of those ways.
struct OpenWays {
  uint rays, open;
  float3 way;
};

OpenWays NoWays(uint rays) {
  OpenWays ways;
  ways.rays = rays;
  ways.open = 0;
  ways.way = 0;
  return ways;
}

// After ray `r` went `direction` (GatherRaySharcFast's word).
void AddWay(inout OpenWays ways, uint r, float3 direction) {
  if (!g_first_open) return;
  ways.open |= 1u << r;
  ways.way += direction;
}

// The light where the open rays end: its shape, and what of it falls on a surface that faces as the pixel's does.
struct FarLight {
  LightShape shape;
  float4 falls;
};

// Asked for in the middle of those rays; where all are open, of all the ways they could have gone, so that the answer
// does not move with them. False where no probe knows it.
bool FarLightAt(SurfaceRays s, float3 origin, float reach, OpenWays ways, out FarLight far_light) {
  const uint open = countbits(ways.open);
  const float3 way = open == ways.rays ? s.normal * (2.0 / 3.0) : ways.way / max(open, 1u);
  return ShapeAt(origin + way * reach - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, -normalize(way), s.normal,
                 far_light.shape, far_light.falls);
}

// A surface's lobe (`middle`, and its mean cosine), or a hair's: as far as `strand` says, all that is not on the head's
// side, which is out of its light already (LightOffStrand).
struct SeenWays {
  float3 middle;
  float cosine;
  float3 out_of_head;
  float strand;
};

// How much of the light gets to the pixel past what stands near: the open rays' part of all. In `falls` each ray counts
// for as much light as comes its way, in `mirrored` as the surface sees that way, too: the light and the lobe blurred to
// what so few rays can tell. Each colour goes by its own light: an arm before a lamp leaves the sky.
void OpenShares(LightShape light, SurfaceRays s, uint2 pixel, uint frame, bool net, OpenWays ways, SeenWays sees,
                out float4 falls, out float4 mirrored) {
  falls = 1;
  mirrored = 1;
  if (countbits(ways.open) == ways.rays) return;
  const float told = 1 - 1.0 / float(ways.rays);
  const LobeShape shape = LobeIn(light);
  const float4 k = LobeOf(LobeCosine(shape.k) * told);
  const float seen_k = LobeOf(sees.cosine * told).x;
  float4 all = 1e-6, open = 0, all_seen = 1e-6, open_seen = 0;
  [loop] for (uint r = 0; r < ways.rays; ++r) {
    const float3 d = net ? RayDirectionNet(s, pixel, frame, r, firstbithigh(ways.rays))
                         : RayDirectionStratified(s, pixel, frame, r, ways.rays);
    const float4 comes = 1 - shape.share + shape.share * LobeLight(k, ShapeToward(light, d));
    const float4 seen = comes * (1e-3 + lerp(exp(seen_k * (dot(sees.middle, d) - 1)),
                                             smoothstep(-0.2, 0.2, dot(sees.out_of_head, d)), sees.strand));
    all += comes;
    all_seen += seen;
    if (((ways.open >> r) & 1u) == 0) continue;
    open += comes;
    open_seen += seen;
  }
  falls = open / all;
  mirrored = open_seen / all_seen;
}

// How much of the day in that light a place takes, by what the bake has from the side it comes from.
float DayOfShape(LightShape light, float3 origin, float3 normal, inout uint state) {
  const float3 weights = float3(0.2126, 0.7152, 0.0722) * light.mean.rgb;
  const float3 side = float3(dot(weights, light.x.rgb), dot(weights, light.y.rgb), dot(weights, light.z.rgb)) -
                      light.mean.a * float3(light.x.a, light.y.a, light.z.a);
  const float3 from = any(side != 0) ? normalize(side) : normal;
  const float4 falls = ShapeOnSurface(light, from);
  return DayShareOfAll(DayPlace(origin, DayFrom(from), state), from, Luminance(falls.rgb) - falls.a);
}
float3 WithDay(float4 light, float on) {
  const float all = Luminance(light.rgb);
  return light.rgb * DayKeeps(all > 0 ? 1 - saturate(light.a / all) : 0, on);
}

// The light from afar on the pixel (its rays started at `origin`), and what the surface mirrors of it if it is asked for.
void FarLightOn(SurfaceRays s, uint2 pixel, uint frame, bool net, float3 origin, FarLight far_light, OpenWays ways,
                bool mirrors, uint model, inout uint state, out float3 falls, out float3 mirrored) {
  SeenWays sees;
  sees.middle = s.normal;
  sees.cosine = 0;
  sees.out_of_head = s.normal;
  sees.strand = 0;
  float4 seen = 0;
#if PATH_INDIRECT_CHAR
  if (mirrors) {
    const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
    GgxLobe(GameRoughness(GBufferB.Load(int3(pixel, 0)).b, model), s.normal, v, sees.middle, sees.cosine);
    seen = LightThroughLobe(far_light.shape, sees.middle, sees.cosine);
    if (model == kGameHair) {
      // The strand as the game finds it (direct_light.hlsli, GameHairTerms): from the normal across it that faces the
      // eye. Square to the eye it cannot be told from that; there its reflection is the round one.
      const float3 along = s.normal * dot(s.normal, v) - v;
      const float lean = length(along);
      sees.strand = smoothstep(0.01, 0.04, lean);
      sees.out_of_head = normalize(GBufferD.Load(int3(pixel, 0)).xyz * 2 - 1);
      seen = lerp(seen, LightOffStrand(far_light.shape, along / max(lean, 1e-4), v, sees.out_of_head), sees.strand);
    }
  }
#endif
  float4 share, share_seen;
  OpenShares(far_light.shape, s, pixel, frame, net, ways, sees, share, share_seen);
  const float on = g_day_shown * DayOfShape(far_light.shape, origin, s.normal, state);
  falls = WithDay(far_light.falls * share, on);
  mirrored = WithDay(seen * share_seen, on);
  if (!all(isfinite(falls))) falls = 0;
  if (!all(isfinite(mirrored))) mirrored = 0;
}

#endif
