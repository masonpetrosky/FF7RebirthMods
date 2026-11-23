// Stage 5's lamps (docs/plan.md, stage 5, "Lamps"): the game's local lights for the probes. Each radial light
// draw's uniforms (docs/recon.md, "The game's lights": 112 bytes of DeferredLightUniforms in an upload ring the CPU
// reads at the draw) become a Lamp; a frame's lamps update a kept list, which keeps a lamp out of view while the
// probes may still hold its light (session 36: the sky that followed the view) and drops one the view holds but the
// game no longer draws; lamps.hlsli lights a ray's hit by them as the game's radial light shader lights a pixel.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <vector>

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
    {"DeferredLightUniforms_Position", 16},  {"DeferredLightUniforms_InvRadius", 28},
    {"DeferredLightUniforms_Color", 32},     {"DeferredLightUniforms_Direction", 48},
    {"DeferredLightUniforms_SpotAngles", 80}, {"DeferredLightUniforms_SourceRadius", 96},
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
  float spot_scale;
  // Lamps build 4: 1 while its coming, going or a change of its colour is recent (the kept list's marks): a probe
  // whose rays meet its reach then follows its light at the base hysteresis (probes.hlsl). A lamp gone is given on that
  // long with no colour, its mark alone.
  uint32_t marked;
  float padding[2];
};
static_assert(sizeof(Lamp) == 64, "lamps.hlsli's Lamp");

// A local light's lamp from its uniforms; false for anything else (the sun's draw has no radius) or a value not finite.
bool FromUniforms(const GameUniforms& u, Lamp* lamp);

// The sphere the game culls a light by (Unreal's: a point light's whole radius; a spot's the cone's bounding sphere,
// FMath::ComputeBoundingSphereForCone), world, cm.
void CullSphere(const Lamp& lamp, float centre[3], float* radius);

// Whether a sphere (world, cm) meets the view's frustum: `clip` the View's TranslatedWorldToClip (row-major as the game
// keeps it: clip = (translated, 1) x clip), `pre` its PreViewTranslation (translated = world + pre). The near plane
// and the four sides (reversed Z puts the far plane at infinity).
bool SphereInView(const float clip[16], const float pre[3], const float centre[3], float radius);

struct Settings {
  uint32_t max_kept = 64;     // the nearest kept, the rest left out
  double keep_seconds = 30;   // a lamp out of view stays this long since it was last drawn
  float reach = 22400;        // cm: ... and while its sphere is this near the camera (the coarsest cascade's reach)
  uint32_t missed_frames = 2;  // a lamp in view the game has not drawn for this many updates is gone
  // Lamps build 4: a lamp that comes, goes or changes its colour by more than colour_change (any channel, relative)
  // is marked for this many updates (frames in the add-on): the probes' change of light's length (probes.cpp's
  // kResponsiveFrames), so the 4 m and 16 m probes, every 8th frame, get their 75 updates at the base hysteresis.
  uint32_t mark_updates = 640;
  float colour_change = 0.02f;
};

struct Stats {
  uint32_t drawn = 0;            // this update's lamps, once each
  uint32_t kept = 0;             // after it
  uint32_t dropped_in_view = 0;  // in view and not drawn
  uint32_t dropped_far = 0, dropped_old = 0, over = 0;  // out of reach, kept too long, past max_kept
  uint32_t marked = 0, gone = 0;  // lamps build 4: kept lamps marked; lamps gone still given (no colour, marked)
};

// The most lamps a frame sends the probes, the kept ones and those lately gone (probes::UploadLamps).
constexpr uint32_t kMaxGiven = 96;

// The lamps the probes light by, across frames.
class KeptList {
 public:
  // This frame's lamps as the game drew them (one lamp drawn twice counts once), the view they were drawn for and the
  // time (s).
  void Update(const std::vector<Lamp>& drawn, const float clip[16], const float pre[3], const float camera[3],
              double now, const Settings& settings);
  // The kept lamps, the nearest first, each `marked` while its coming or a change of its colour is recent.
  const std::vector<Lamp>& lamps() const { return lamps_; }
  // What a frame gives the probes (at most kMaxGiven): the kept lamps, then the lamps gone within mark_updates, no
  // colour, marked (a probe that took their light lets it go at the base hysteresis).
  const std::vector<Lamp>& given() const { return given_; }
  const Stats& stats() const { return stats_; }
  void Clear();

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
  };
  std::vector<Entry> entries_;
  std::vector<Entry> gone_;  // lamps gone, their marks running out
  std::vector<Lamp> lamps_, given_;
  Stats stats_;
};

// Whether two lamps are the same light: the same position (within 1 cm) and radius (within 0.1%).
bool SameLight(const Lamp& a, const Lamp& b);

// The most lamps a frame sends the probes (probes::UploadLamps).
constexpr uint32_t kMaxLamps = 64;

}  // namespace ff7rt::lamps
