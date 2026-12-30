// Stage 5's lamps (docs/plan.md, stage 5, "Lamps"): the game's local lights for the probes. Each radial light
// draw's uniforms (docs/recon.md, "The game's lights": 112 bytes of DeferredLightUniforms in an upload ring the CPU
// reads at the draw) become a Lamp; a frame's lamps update a kept list, which keeps a lamp out of view while the
// probes may still hold its light (session 36: the sky that followed the view) and drops one the view holds but the
// game no longer draws; lamps.hlsli lights a ray's hit by them as the game's radial light shader lights a pixel.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <vector>

#include "lamps/lamp_lift.hpp"
#include "lamps/lamp_marks.h"
#include "lamps/lamp_pattern.h"

namespace ff7rt::lamps {

// The game's DeferredLightUniforms as its radial lights' pixel shader declares them (b2 in Kalm and the market; the
// offsets our lamps read are checked against each pipeline's own reflection: kUniformMembers).
struct GameUniforms {
  float distance_fade_mad[2];
  int32_t context_bits;  // LightContextBitField
  float padding0;
  float position[3];  // world, cm
  float inv_radius;   // 1 / the light's radius (cm); 0 for the sun's draw
  float color[3];     // its irradiance at 1 cm, facing it: the units of the sun's Color
  float reserved0;
  float direction[3];  // a spot's axis, toward the light (the shader takes dot(L, Direction))
  float reserved1;
  float tangent[3];
  float reserved2;
  float spot_angles[4];  // x the outer cone's cosine (-2: a point light), y 1 / (cos inner - cos outer)
  float source_radius;   // cm
  float source_length;
  float reserved3, reserved4;
};
static_assert(sizeof(GameUniforms) == 112, "the game's DeferredLightUniforms");

// The members our lamps read, by the names the game's shaders declare, at their offsets in GameUniforms.
struct UniformMember {
  const char* name;
  uint32_t offset;
};
inline constexpr UniformMember kUniformMembers[] = {
    {"DeferredLightUniforms_Position", 16},     {"DeferredLightUniforms_InvRadius", 28},
    {"DeferredLightUniforms_Color", 32},        {"DeferredLightUniforms_Direction", 48},
    {"DeferredLightUniforms_Tangent", 64},      {"DeferredLightUniforms_SpotAngles", 80},
    {"DeferredLightUniforms_SourceRadius", 96},
};
inline constexpr size_t kUniformMemberCount = sizeof(kUniformMembers) / sizeof(kUniformMembers[0]);

// A lamp as lamps.hlsli reads it (64 bytes a lamp).
struct Lamp {
  float position[3];  // world, cm
  float inv_radius;
  float color[3];
  float source_radius;
  float direction[3];
  float spot_cos;  // -2: a point light
  float
      spot_scale;  // (a point light's direction and scale: 0, or what it is given beside its own light: lamp_lift.hpp)
  // The kept list's marks (lamp_marks.h). FF7RT_LAMP_MARKED, lamps build 4: its coming, going or a change of its colour
  // is recent: a probe whose rays meet its reach then follows its light at the base hysteresis (probes.hlsl). A lamp
  // gone is given on that long with no colour, its mark alone. The others are for path tracing's direct light, which
  // takes the place of the game's light draws: it lights by the lamps the game drew this frame, each at the game's own
  // brightness, whatever the fade `color` is in for the bounced light.
  uint32_t marked;
  // A game light uses zero or a stamped index into its angular image pool, a lamp found in the picture its number
  // there, without the high bit (found_lamps.hpp).
  uint32_t key;
  uint32_t FoundKey() const { return (key & FF7RT_PATTERN_BIT) != 0 ? 0 : key; }
  // 1 for a broad unshadowed spot, -1 for a lamp the game shadows, else 0.
  float extra;
  // The artists put such spots beside a face for a shot, often behind the set's walls. Nothing in the scene shines
  // there, so our light has none of them (docs/look.md, rule 1).
  bool FromNowhere() const { return extra > 0; }
};
static_assert(sizeof(Lamp) == 64, "lamps.hlsli's Lamp");

// Assign the same slot on successive frames. An image persists with its
// off-screen lamp until that slot is recycled. The GPU verifies the whole
// stamp so a retained lamp never reads another fixture's image.
class PatternSlots {
 public:
  uint32_t Take(const Lamp& lamp, uint64_t frame);

 private:
  struct Entry {
    Lamp lamp;
    uint64_t frame;
  };
  std::vector<Entry> slots_;
};

// A local light's lamp from its uniforms; false for anything else (the sun's draw has no radius) or a value not finite.
bool FromUniforms(const GameUniforms& u, Lamp* lamp);

// The sphere the game culls a light by (Unreal's: a point light's whole radius; a spot's the cone's bounding sphere,
// FMath::ComputeBoundingSphereForCone), world, cm.
void CullSphere(const Lamp& lamp, float centre[3], float* radius);

// The sphere whose view says whether the game would draw the light's source (the kept list's in-view rules): a lamp's
// cull sphere; that of one found in the picture (Lamp::FoundKey) what glows itself, at its middle and as large.
void ViewSphere(const Lamp& lamp, float centre[3], float* radius);

// Whether a sphere (world, cm) meets the view's frustum: `clip` the View's TranslatedWorldToClip (row-major as the game
// keeps it: clip = (translated, 1) x clip), `pre` its PreViewTranslation (translated = world + pre). The near plane
// and the four sides (reversed Z puts the far plane at infinity).
bool SphereInView(const float clip[16], const float pre[3], const float centre[3], float radius);

// A pixel rectangle, [left, right) x [top, bottom) (D3D12_RECT's layout).
struct Box {
  int32_t left, top, right, bottom;
};

// A local light's box on screen (stage 3's local shadows: Tier 1's scissor, Tier 2's copy): its cull sphere, 1.02 x,
// projected by `clip` (nullptr: none known, the whole of `bounds`), 4 px wider each way, within `bounds` (the draw's
// viewport and scissor); `viewport` its x, y, width and height. False when the sphere is out of view or behind the
// near plane; the whole of `bounds` when its box crosses the near plane. `edge`: the camera's distance to the cull
// sphere (cm, negative inside it), set whatever the result.
bool ScreenBox(const Lamp& lamp, const float* clip, const float pre[3], const float camera[3], const float viewport[4],
               const Box& bounds, Box* out, float* edge);

// Tier 2's lamps (docs/plan.md, stage 3, build 39): the game's unshadowed lamps that qualify, the nearest first (by
// the distance to their cull sphere, ScreenBox's `edge`), as many as `count` and a budget of their boxes' area allow
// (`screens`, in screens: Tier 2's cost is about 0.02 ms a lamp and 0.06 ms a screen of boxes). A lamp's draw is
// decided before the frame's later lamps are drawn, so the nearest are known from the frame before: this frame takes
// the lamps nearer than the bound half way between the last lamp the frame before's nearest took and the next (half
// way: a lamp at the bound does not come and go from one frame to the next as the camera moves), at most `count` of
// them (count / 8 more, at least 2, for lamps that cross the bound together) and 1.25 x the budget. A frame that knows
// no bound (the first, a cut's, one after a frame whose lamps all fit) takes those drawn first (build 38 took the first
// 16 drawn within 25 m: in capture 9367 that left out the lamp whose sphere held the camera, drawn 18th of the 20 that
// qualified, and the far lamps whose light the shadows change most there), the near ones past the count and the budget:
// the game draws the lamps of other houses before the room's own, and at 4 of 9 cuts in Chapter 2's opening the
// room's floor lamp shone through its post for a frame (2026-12-25).
class NearestPick {
 public:
  // At a qualifying lamp's draw in the game's frame `frame` (its View's frame number; `cut`: a camera cut's first), its
  // box's area in screens: noted for the next frame's bound; true when this frame shadows it. A frame ends where the
  // next one's first lamp comes. (It ended at the present until 2026-12-24. Generated frames are presented too, with no
  // lamp drawn before them, and each made the next frame take its lamps in the order they are drawn.)
  bool Take(uint32_t frame, bool cut, float edge, float screens, uint32_t count, float budget);
  float bound() const { return bound_; }

  // In a frame that knows no bound, lamps nearer than this (cm) may take this many times the count and the budget.
  static constexpr float kNear = 2000;
  static constexpr uint32_t kNearOver = 4;

 private:
  static constexpr float kNoBound = 3.0e38f;
  struct Noted {
    float edge, screens;
  };
  void EndFrame(uint32_t count, float budget);
  std::vector<Noted> noted_;
  uint32_t frame_ = 0;
  float bound_ = kNoBound;
  uint32_t taken_ = 0;
  float spent_ = 0.0f;
};

// A single hall can draw more than 512 lights (529 on the ship). Reserve
// the same amount again for lamps fading out during a complete view change.
constexpr uint32_t kMaxLamps = 1024;
constexpr uint32_t kMaxGiven = 2 * kMaxLamps;

struct Settings {
  // The nearest kept, the rest left out. Every lamp since the grid (docs/plan.md, "Every lamp, through a grid"): the
  // 64 nearest the camera gave capture 9367's room 0.38x its lamps' light (the far ones the large bright ones).
  uint32_t max_kept = kMaxLamps;
  // A lamp out of view stays this long since it was last drawn. Build 47: 300 s (was 30): the lamps cost little since
  // build 46, and every drop is a change of light (session 81: standing still, 193 dropped in 5 s).
  double keep_seconds = 300;
  float reach = 22400;         // cm: ... and while its sphere is this near the camera (the coarsest cascade's reach)
  uint32_t missed_frames = 2;  // a lamp in view the game has not drawn for this many updates is gone
  // Lamps build 4: a lamp that comes, goes or changes its colour by more than colour_change (any channel, relative)
  // is marked for this many updates (frames in the add-on): the probes' change of light's length (probes.cpp's
  // kResponsiveFrames), so the 4 m and 16 m probes, every 8th frame, get their 75 updates at the base hysteresis.
  uint32_t mark_updates = 640;
  float colour_change = 0.02f;
  // 2026-12-29. The bounce cache's cells hear only of a lamp that comes, goes, moves or gives another light: more than
  // tell_change of it new or gone since it last told (a flame flickers by a tenth or two, and what it lights is its
  // mean), and for this many updates: four of the memories they then have (FF7RT_LAMP_TELLS).
  uint32_t tell_updates = 160;
  float tell_change = 0.3f;
  // Build 47 (session 81: lamps' light switched on and off as the user ran round The Hold's bar): a lamp's light comes
  // and goes over fade_seconds, a smoothstep in time (0: at once, the rule before); past the cap a kept lamp yields
  // only to a new one keep_margin cm nearer, so the lamps at the list's edge do not flip as the camera moves a step.
  double fade_seconds = 1.0;
  float keep_margin = 1000;
  // A lamp is surely in a view when its sphere shrunk to this share of its radius meets it. The game draws a lamp
  // while its own bound of it meets the view, and that bound is not ours: the engine's stock sphere for a spot lies
  // half-way down the cone, ours is the cone's smallest. Ours shrunk by half is within that one whatever the cone, so
  // a lamp surely in view is one the game draws if it is on. Two rules go by it (2026-12-09, "lighting noticeably pops
  // in as I run around": the first look down the ship's hall brought 214 lamps, and the hall's light with them, in
  // over a second):
  //  - a new lamp that was not surely in the last update's view was not switched on, the view turned to it: what it
  //    lights comes into the picture lit, as in the game's own lighting, so it is there at once. One that comes on
  //    within the view (the game's draw distance, a switch) still comes in over fade_seconds, and a lamp that goes
  //    still goes over them;
  //  - a kept lamp the game does not draw has gone only if it is surely in view (before, by our whole sphere: a lamp at
  //    the picture's edge that the game had culled was dropped, and came in anew at the next look that way).
  // In a new view (the first update, or the one after NewView: a camera cut) there is no picture a step would show in:
  // every lamp it brings is there at once, every fade under way ends, and
  // an in-view game lamp it no longer draws goes on the first update.
  // 0: the rules of build 47 (every lamp in over fade_seconds whatever the view; in view by our whole sphere).
  float sure_share = 0.5f;
  // 2026-12-24. A game lamp that moves (a spell's, a lantern in a hand) or whose reach changes is the same lamp: one
  // drawn the update before, surely in view and not drawn now is the nearest new one of its kind within this many cm
  // (0: none is). At the edge we also require the same shape and matching motion from a lamp in view. This applies
  // within a shot, including the second frame when both of its first two frames are marked as cuts.
  float move_near = 150;
  // 2026-12-24. The game's cutscenes light every shot by lamps of its own, a metre or two from the faces and gone with
  // the shot. The next shot's view may not hold them, so the rule above kept them lit. At a cut a lamp the new shot
  // does not draw is let go at once, in view or not, if its source is a studio light's (over studio_radius cm: the
  // fixtures of the towns have at most 25) or it was drawn in this one shot alone, for less than shot_seconds.
  float studio_radius = 25;
  double shot_seconds = 15;
  // The light the lamps are given beside their own (lamp_lift.hpp), by the picture's white (nits: 1 over the frame's
  // pre-exposure; 0: the last one known, and while none is no lamp is given any). With a lamp new in play it comes in
  // over fade_seconds, whether or not that came with the view: it reaches farther than the lamp the game draws, into
  // what the last picture showed without it. A change of the white is followed over white_seconds. At a cut all of it
  // is there at once. Two things of a cut's may come `late` updates after it: its own white, and the lamps found in its
  // picture (found_lamps.hpp). They are there at once too and make it a cut again: `next_shot` its number then (as
  // NewView's).
  LiftSettings lift;
  float white = 0;
  double white_seconds = 0.5;
  uint32_t late = 8;
  int next_shot = -1;
};

struct Stats {
  uint32_t drawn = 0;                                   // this update's lamps, once each
  uint32_t kept = 0;                                    // after it
  uint32_t telling = 0;                                 // of the given ones, with FF7RT_LAMP_TELLS
  uint32_t dropped_in_view = 0;                         // in view and not drawn
  uint32_t dropped_far = 0, dropped_old = 0, over = 0;  // out of reach, kept too long, past max_kept
  uint32_t dropped_shot = 0;                            // the last shot's own (Settings::studio_radius)
  uint32_t marked = 0, gone = 0;  // lamps build 4: kept lamps marked; lamps gone still given (no colour, marked)
  uint32_t fading_in = 0, fading_out = 0;  // build 47: kept lamps given with part of their colour; lamps going
  // Settings::sure_share: the lamps new this update, those of them there at once (they came with the view), and
  // whether the update's view was a new one (the first, or a camera cut's).
  uint32_t came = 0, came_at_once = 0;
  bool new_view = false;
  uint32_t cut = 0;     // the lamps a camera cut brought, took or gave another light (KeptList::NewView's `shot`)
  uint32_t lifted = 0;  // Settings::lift: the kept lamps given light beside their own,
  float strongest = 0;  // the most one has with it (cd),
  float white = 0;      // and the white they go by (nits)
  uint32_t moved = 0;   // Settings::move_near: kept lamps found moved
  // The box round twice the reach of `cut`'s lamps (world, cm; none: its low side over its high): past it a lamp's
  // light comes off what it lights alone, seen small.
  float cut_low[3] = {1e30f, 1e30f, 1e30f}, cut_high[3] = {-1e30f, -1e30f, -1e30f};
};

// The lamps the probes light by, across frames.
class KeptList {
 public:
  // This frame's lamps as the game drew them (one lamp drawn twice counts once), the view they were drawn for and the
  // time (s).
  void Update(const std::vector<Lamp>& drawn, const float clip[16], const float pre[3], const float camera[3],
              double now, const Settings& settings);
  // The kept lamps, the nearest first, each `marked` while its coming or a change of its colour is recent; build 47:
  // each with its colour times its fade (coming in over fade_seconds).
  const std::vector<Lamp>& lamps() const { return lamps_; }
  // What a frame gives the probes (at most kMaxGiven): the kept lamps, the lamps going (build 47: their colour fading
  // out, marked), then the lamps gone within mark_updates, no colour, marked (a probe that took their light lets it go
  // at the base hysteresis).
  const std::vector<Lamp>& given() const { return given_; }
  // For the direct light's lists: each lamp's index in the previous Update's given() -> its index in this Update's
  // given()
  // (~0u if gone or dropped); and the other way, each of this Update's in the previous one's (~0u if it was not there).
  const std::vector<uint32_t>& remap() const { return remap_; }
  const std::vector<uint32_t>& before() const { return before_; }
  const Stats& stats() const { return stats_; }
  void Clear();
  // The next update's view is not the last one's a moment on (a camera cut): the lamps it brings come at once, and
  // the fades under way end in it (Settings::sure_share). `shot`: the count of the shots (probes::NextShot), for the
  // marks of the lamps that come, go or give another light with it (lamp_marks.h); -1: none.
  void NewView(int shot = -1) {
    have_last_view_ = false;
    view_shot_ = shot;
  }

 private:
  struct Entry {
    Lamp lamp;
    double last_drawn;
    uint32_t missed;     // updates in view without being drawn
    uint32_t mark_left;  // updates it stays marked
    // Kept before this update, so its light is in the probes. Lamps build 5: only such a lamp can go; a lamp new this
    // update and past max_kept never lit them (session 44's bar: 173 lamps beyond the 64 nearest were drawn, cut and
    // counted gone every frame, their marks never running out).
    bool was_kept;
    // Build 47: how far its light is in, 0-1 (linear in time; given as its smoothstep), and whether it is going (its
    // fade falling; drawn again it comes back from where it is).
    float fade;
    bool leaving;
    uint32_t prev_given_index = ~0u;
    double came = 0;     // when (s)
    bool drawn = false;  // the game drew it this update (Lamp::marked)
    // The shots (NewView starts one) it was drawn in, and the last of them.
    uint32_t shots = 1, last_shot = 0;
    // The count of the shots (NewView's) as a cut brought it, took it or gave it another light; -1: none did.
    int cut = -1;
    // Settings::lift: what it is given now, how far that is in (0-1, linear in time) and what it was at its last mark.
    Lift lift;
    float lift_in = 0, lift_marked = 0;
    // Settings::tell_updates: how many it still tells for, and its light when it last began to.
    uint32_t tell_left = 0;
    float told[3] = {};
  };
  static uint32_t ChangeMarks(const Entry& e);
  Lamp Given(const Entry& e) const;
  // Follows the white (Settings::white). Whether it is a cut's own that has come only now.
  bool SeeWhite(const Settings& settings, double dt, bool new_view);
  double last_now_ = -1;                         // the last update's time (s); below 0, none
  float last_clip_[16] = {}, last_pre_[3] = {};  // the last update's view (Settings::sure_share)
  bool have_last_view_ = false;
  bool was_new_view_ = false;  // (a cut's second frame may be called a new view too: the same shot)
  uint32_t shot_ = 0;
  int view_shot_ = -1;  // NewView's `shot` for the next update
  std::vector<Entry> entries_;
  std::vector<Entry> gone_;  // lamps gone, their marks running out
  std::vector<Lamp> lamps_, given_;
  std::vector<uint32_t> remap_, before_;
  float white_ = 0;
  uint32_t late_ = 0;  // updates left in which a jump of it, or a lamp found, is a cut's
  LiftSettings lift_;
  std::vector<Lamp> own_;  // (for LiftsFor: the kept lamps as the game has them)
  std::vector<Lift> lifts_;
  Stats stats_;
};

// One update of the game's lamps as LampLog=3 records it into the DumpFolder's *.lamps, its `count` lamps after it;
// tests/lamps_replay.cpp plays the files back through a kept list. `cut`: NewView came before it.
struct Recorded {
  double seconds;
  float clip[16], pre[3], camera[3];
  uint32_t cut, count;
};
static_assert(sizeof(Recorded) == 104 && sizeof(Recorded) % alignof(double) == 0);

// Whether two lamps are the same light: the same position (within 1 cm), key and (keyless, the game's) radius
// (within 0.1%).
bool SameLight(const Lamp& a, const Lamp& b);

// Build 47: a lamp's share of its colour at fade f (0-1, linear in time): a smoothstep, its steepest 1.5 f a second's.
float FadeShare(float f);

// The lamps' world grid (docs/plan.md, stage 6, "Every lamp, through a grid"): written after a frame's lamps in their
// upload slot, so that a hit tests only the lamps whose cull sphere meets its cell (lamps.hlsli, LampsOverPi; capture
// 9367: at most 6 of 125 lamps reach a point). Two grids: a wide one over every lamp's sphere, and near the camera one
// of finer cells, read first (the ship's hall with its 529 lamps: a cell of the wide one, 5.3 m, lists 75 that bring a
// light beside their own, one of 1.5 m at most 44: path tracing's direct light 0.3 to 0.4 ms a frame less). Their
// headers, in words: origin (world, cm, float3), 1 / the cell's size (float); the cells along x, y, z (uint3; 0: no
// such grid; without the wide one every lamp is tested), the entries' start in bytes from the headers' start (uint);
// then for each grid a uint2 a cell, x fastest: lamp_marks.h's words of what it lists; then the entries, a uint each: a
// lamp's index in the low 16 bits. A cell lists first the lamps that have no light but the game's, then of those with
// one beside it (lamp_lift.hpp) those whose own light reaches the cell and then the rest, each in the lamps' order;
// last the gone ones (no colour: there for their marks). So the direct light reads the lamps that the game would light
// the cell by, and no more for the light that others have been given. Of those with such a light the high 16 bits of an
// entry say how much of it there is theirs, summed up to and with each, in 65535ths: by that a surface draws one.
constexpr uint32_t kGridHeaderBytes = 64;
constexpr uint32_t kGridMaxCells = 4096;
constexpr uint32_t kGridMaxEntries = 16384;
constexpr float kGridMinCell = 50;  // cm
// The near one: 30 m a side, the camera in its middle; less (12 at the least) where the lists would not fit.
constexpr uint32_t kNearGridSide = 20;
constexpr float kNearGridCell = 150;  // cm
constexpr uint32_t kNearGridMaxEntries = 65535;
constexpr uint64_t kGridMaxBytes = kGridHeaderBytes +
                                   (uint64_t{kGridMaxCells} + kNearGridSide * kNearGridSide * kNearGridSide) * 8 +
                                   (uint64_t{kGridMaxEntries} + kNearGridMaxEntries) * 4;
// What BuildGrid made, for the log and the tests: the wide grid.
struct GridStats {
  uint32_t dims[3] = {};  // 0: no cells, every lamp tested at every hit
  float cell = 0;         // cm
  uint32_t entries = 0;
  // The most lamps a cell lists; the most whose own light reaches one, and the most that bring it one beside that.
  uint32_t most = 0, most_own = 0, most_lifted = 0;
  uint32_t coarsened = 0;  // times its cells were grown to keep within kGridMaxEntries
  // The near one: its entries (0: none), the most by their own light in a cell and by one beside it.
  uint32_t near_side = 0;  // cells
  uint32_t near_entries = 0, near_own = 0, near_lifted = 0;
};
// The grid over `count` lamps' cull spheres (a gone lamp's too: its mark reaches as far), cubic cells of at least
// kGridMinCell, as many as kGridMaxCells allow; past kGridMaxEntries, cells 1.25 times larger until they fit (build 45:
// before, the header alone, every lamp tested at every hit; session 79, a short walk at The Hold's bar: 400 lamps given
// and the ambient light's pixel pass 1.2 ms slower until the 180 gone ones left). The header alone only when every lamp
// in one cell is past kGridMaxEntries. `eye`: the camera (world, cm), for the near one; none without it. Appends its
// bytes to `out`; `stats`, if given, what it made.
void BuildGrid(const Lamp* lamps, uint32_t count, std::vector<uint8_t>* out, GridStats* stats = nullptr,
               const float* eye = nullptr);

}  // namespace ff7rt::lamps
