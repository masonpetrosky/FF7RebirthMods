// Daylight by the game's own bake: what of the sun and the sky gets to a place (bake_grid.h; docs/recon.md, "Daylight
// within, by the bake"). All the rays that bring bounced light and reflections go by it.
//
// A ray that finds no wall sees the sky, and one that finds none toward the sun is lit by it. In a cave that is wrong
// most of the time: our scene is what the game draws, and the backs of its rocks, what its culling left out, the seams
// between two of its meshes and whatever the camera has not looked at yet are holes in it. In the open light of 70,000
// lux a hole of a thousandth is as bright as every lamp in there. The bake was made from the whole level, so it tells
// how much of the day gets to a place, from each of six sides; what it cannot tell is through which opening.
//
// So the two are put together. Outside, where the bake is a tenth or more of the light in the open, a ray's daylight
// counts whole. Within a hundredth it is held to the bake's word: our probes know how much daylight our scene brings to
// a place from each side (DayBrings), and where that is more than kDayMore (bake_grid.hpp) times what the bake has from
// there, all of it is scaled down to that. So the day looks in through the openings the rays find and lights the place
// as much as the bake says: as much through a cave's gate alone as with half the cave not drawn yet. Where our scene is
// whole and the bake is what the sun and the sky make of the place, nothing is held back at all. Between the two one
// goes over into the other. The day's light comes in by way of other surfaces too (`DayThrough`): each light we keep
// says how much of it began as the sun's or the sky's.
//
// The bake's word goes the other way too, for what is shown alone. A room in this game has more of the day than its
// windows let in: Kalm's inn looks out from under a deep roof on dark walls and machines, 50 nits of light, and has 25 to
// 80 in the room, where our rays bring 1 to its far wall. So on a surface within, the day is raised to what the bake has
// on that side, all that falls there by one factor, and by kDayRaise (bake_grid.hpp) times at the most (`RaiseOf`). The
// bake has the room's lamps in it too: what the room has of light that is not the day's is taken off that first, or a
// room with its lamps on by day would have the artists' light twice over. The rays say through which window the day comes
// and what stands in its way; as far from the windows as the factor ends, it falls off as they say, and what lights the
// room there is its lamps. It is raised where it is shown and never on its way: light would raise itself from wall to
// wall. A mirror shows the window as it is, and a wall as the eye sees it there (fill_light.hlsli, SeenLight). And where
// the bake has next to nothing of the light in the open, in a cave, nothing is raised: what our scene brings there may
// come in by a hole.
//
// Of the sun on a surface within, what that gives back is held to kSunGives times what the bake has from that side
// (`DaySun`). And a region may have no sun at all by the artists' word, as the Mythril Mine (sun_scale.hlsli). Its gate
// is where that goes wrong for us: what comes in there is the light of the ground before it, which lies in the sun. So
// their word is taken for what lies within, and in the open the sun shines (`SunWithin`).
//
// Include after the declarations of SkyLevelIn, ViewRows, to_sun and Random (probes_common.hlsli).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_BAKE_LIGHT_HLSLI
#define FF7RT_BAKE_LIGHT_HLSLI

#include "bake_cells.hlsli"

// How many times what the bake has from a surface's side that may give back of the sun: against a hole in our scene that
// lets the whole sun on the floor of a cave. (A true patch of it in a room gives back 30 times and more: the bake's
// probes stand metres apart, and few of them know of it. What comes of it to the places round it is held there.)
static const float kSunGives = 64;

// The grid's header (bake_grid.h): the light in the open, how many times the bake the daylight may be (0: no grid), a
// shut and an open place's shares.
float4 DayHeader() { return asfloat(SkyLevelIn.Load4(kGridHeaderAt)); }
bool DayGrid() { return SkyLevelIn.Load(kGridHeaderAt + 4) != 0; }
// How many times the day is raised at the most where it is shown (1: never), and up to how many times the bake's level.
float2 DayMostRaise() { return asfloat(SkyLevelIn.Load2(kGridRaiseAt)); }

// A place: its cell of the bake (0 outside of every place the game lit, and without a grid), where it is (translated
// world) and the random numbers that picked the cell, for the probes' answer (DayBrings).
struct DayAt {
  uint2 cell;
  float3 at, near;
};

// How bright a surface at a place that faces `d` is by the daylight our scene brings there, before any is held back
// (nits; probes_common.hlsli).
float DayBrings(DayAt place, float3 d);
// A ray's light is taken for that of a 64th of its side at the least, for an opening that no probe round the place has
// seen.
static const float kDayRare = 1.0 / 64;
// Where the day is raised, by a place's share of the light in the open from its brightest side (stops): none under the
// first, all from the second on.
static const float kDeep = -13, kWithin = -10;
// How far a ray brings what it met as the eye sees it there: 0 light on its way to a surface, 1 a mirror's (glossy.hlsli,
// water_reflect.hlsl). A mirror shows the window as it is, and its light takes none of that raise.
static float g_mirror = 0;
// What the day's part of a surface's light is raised by, for the rays that bring what the surface shows
// (room_cells.hlsli, DayShow). 1 for all light on its way: the probes' rays and the cells'.
static float g_day_shown = 1;

// A cell's word, if the grid holds that cell now.
bool DayWord(uint level, int3 cell, inout uint2 word) {
  const uint2 found = SkyLevelIn.Load2(GridAddress(level, cell));
  if ((found.y >> 16) != GridTag(cell)) return false;
  word = found;
  return true;
}

// The bake's cell at `p` (translated world) moved by `off` cells: the one that is in, or within kDayBlend of a cell's
// border one of the two at random by their nearness, so that a surface shows no cells: the fine grid's, else the coarse
// one's. 0 without a grid, and past its end: there everything is open.
//   A house's walls are thinner than a cell, and behind them is the day. So `off` leads out of the surface `p` is on,
//   and on along the ray that starts there or back along the one that met it (DayFrom, DayMet): that way is open, and
//   in a corner it leads away from the other wall too.
static const float kDayBlend = 0.5;
float3 DayNear(float3 near) { return 0.5 + kDayBlend * (near - 0.5); }
DayAt DayPlace(float3 p, float3 off, inout uint state) {
  DayAt place;
  place.cell = 0;
  place.at = p;
  place.near = 0;
  if (!DayGrid()) return place;
  const float3 world = p - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  place.near.x = Random(state);
  place.near.y = Random(state);
  place.near.z = Random(state);
  for (uint level = 0; level < kGridLevels; ++level) {
    if (DayWord(level, int3(floor(world / GridCellCm(level) + off + DayNear(place.near) - 0.5)), place.cell)) break;
  }
  return place;
}

// `off` for a ray that starts from a surface (its normal in g_day_from; 0: in the air) and goes `direction`, and for a
// surface facing `normal` that it met `t` cm on.
static float3 g_day_from = 0;
float3 DayFrom(float3 direction) { return 0.75 * g_day_from + 0.5 * direction; }
float3 DayMet(float3 normal, float3 direction, float t) {
  return 0.75 * normal - direction * min(t * (1.0 / float(kGridFineCm)), 1.0);
}

bool DayBaked(DayAt place) { return GridBaked(place.cell); }

// How bright a cell is from its brightest side, as a share of the light in the open: the log2, from -16 to 0. 0 where
// the game has no bake.
static const float kDarkest = -16;
float DayBright(uint2 cell) {
  if (!GridBaked(cell)) return 0;
  const uint3 a = uint3(cell.x, cell.x >> 8, cell.x >> 16) & 255u;
  const uint3 b = uint3(cell.x >> 24, cell.y & 255u, (cell.y >> 8) & 255u);
  const uint3 most = max(a, b);
  const float level = (float(max(most.x, max(most.y, most.z))) - 1) * (kGridStops / 254.0) - kGridFloor;
  return clamp(level - log2(max(DayHeader().x, 1e-9)), kDarkest, 0.0);
}
// And at a point (translated world, `off` as DayPlace's), from the cell it is in.
float DayBrightAt(float3 p, float3 off) {
  if (!DayGrid()) return 0;
  const float3 world = p - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  uint2 word;
  for (uint level = 0; level < kGridLevels; ++level)
    if (DayWord(level, int3(floor(world / GridCellCm(level) + off)), word)) return DayBright(word);
  return 0;
}

float DayLevel(DayAt place, float3 d) { return GridLevel(place.cell, d); }
// And from its brightest side (the light in the open where the game has no bake).
float DayMost(DayAt place) { return exp2(DayBright(place.cell)) * DayHeader().x; }
// How far a place of that level is open to the day, 0 to 1.
float DayOpenness(float level) {
  const float4 header = DayHeader();
  return smoothstep(header.z, header.w, log2(max(level, 1e-9) / max(header.x, 1e-9)));
}
// And a place by its brightest side.
float DayOpen(DayAt place) { return DayOpenness(DayMost(place)); }

// The share a place takes of a light of `nits` that may be `most` there, as far as the place is shut off from the day.
float DayHeld(float open, float most, float nits) {
  return open < 1 && nits > most ? exp2((1 - open) * log2(max(most, 1e-9) / nits)) : 1.0;
}

// The share it takes of the day's light, `nits`, along a ray that goes `d`: by all the daylight that comes from that
// side in our scene, so that a gate and half a cave not there yet bring the same; but a ray as dim as the place itself
// (the day off a wall or a body beside it, held there already) comes whole.
float DayShare(DayAt place, float3 d, float nits) {
  const float level = DayLevel(place, d), open = DayOpenness(level), most = DayHeader().y * level;
  if (open >= 1 || nits <= most) return 1;
  return DayHeld(open, most, min(max(DayBrings(place, d), kDayRare * nits), nits));
}

// How far the day is raised, 0 to 1, where the bake has `level` in a place that bright (DayBright); and what it is raised
// by there, where our scene brings that much of it and the room has `rest` of the bake's level by other light.
float RaisedWithin(float level, float bright) {
  return (1 - DayOpenness(level)) * smoothstep(kDeep, kWithin, bright);
}
float RaiseOf(float level, float brings, float rest, float within) {
  const float2 most = DayMostRaise();
  if (!(most.x > 1)) return 1;
  return exp2(within * clamp(log2(max(most.y - rest, 1e-6) * level / max(brings, 1e-9)), 0.0, log2(most.x)));
}

// What is left of a light, `day` of it the day's, of which a share `on` is let through. (A test's picture shows one of
// the two parts alone.)
float DayKeeps(float day, float on) { return (DayPart() == 1 ? 0 : 1 - day) + (DayPart() == 2 ? 0 : day * on); }

// The share a place takes of the sky's light along a ray from it. `on`, here and below: what the places a path came by
// before this one let through of the day.
float DaySky(DayAt place, float on, float3 direction, float3 sky) {
  return DayKeeps(1, on * (DayBaked(place) ? DayShare(place, direction, Luminance(sky)) : 1.0));
}

// What the artists' region leaves of the sun at a place (kSunRegionAt: the share it takes off): all of it in the open.
// Asked before a ray to the sun, which is not worth its while where this is 0.
float SunWithin(DayAt place) {
  const float taken = asfloat(SkyLevelIn.Load(kSunRegionAt));
  if (taken == 0) return 1;
  return 1 - taken * (!DayGrid() ? 1.0 : DayBaked(place) ? 1 - DayOpen(place) : 0.0);
}

// What of the sun's light a surface facing `normal` at a place gets, once a ray toward it is free: all of it would have
// the surface give back `nits`.
float DaySun(DayAt place, float3 normal, float nits) {
  return DayBaked(place) ? DayHeld(DayOpen(place), kSunGives * DayLevel(place, -normal), nits) : 1.0;
}

// The light a surface facing `normal` gives off there by the bake alone (nits), `reflects` of what falls on it: what a
// path that goes on from it is likely to bring.
float DayGives(DayAt there, float3 normal, float reflects) {
  return reflects * (DayBaked(there) ? DayLevel(there, normal) : DayHeader().x);
}

// What a place takes of the light (`nits`) that comes to it along a ray from another place: all but the day's, `day` of
// it, and that as its own daylight.
float DayThrough(DayAt place, float on, float3 direction, float nits, float day) {
  return DayKeeps(day, day > 0 && DayBaked(place) ? on * DayShare(place, direction, nits * day) : on);
}
// The share a place takes of the day where all of it that comes from the side of `d` is known: `nits` on a surface that
// faces there.
float DayShareOfAll(DayAt place, float3 d, float nits) {
  if (!(nits > 0) || !DayBaked(place)) return 1;
  const float level = DayLevel(place, d);
  return DayHeld(DayOpenness(level), DayHeader().y * level, nits);
}
// DayThrough where that light is all that comes from the ray's side (the cascades' at its end): once held already.
float DayThroughFar(DayAt place, float on, float3 direction, float nits, float day) {
  return DayKeeps(day, on * DayShareOfAll(place, direction, nits * day));
}
// The path goes on from the next place, likely to bring `nits` by the bake.
void DayGoesOn(DayAt place, float3 direction, float nits, inout float on) {
  if (DayBaked(place)) on *= DayShare(place, direction, DayHeader().y * nits);
}

#endif
