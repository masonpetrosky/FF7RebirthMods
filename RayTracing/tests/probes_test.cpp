// Offline test of stage 5's probes (src/probes.hlsl, src/probes.cpp; docs/plan.md, stage 5, "Step 2, revised after
// session 37") on Kalm's scene (tests/gi_scene.hpp: the scene, SampleGI's dispatch, the sun), the sky fitted to the bake
// first as the add-on fits it (64 frames of gi::RecordSky). Checked first, before the probes: the faces the camera sees
// of our environment (an outside each, tests/gi_reference.hlsl's Facing) are fronts by DXR's flag at least 90% of the
// time (the probes tell inside from outside by the faces their rays meet; the game winds its fronts counter-clockwise,
// docs/recon.md). Then, as the probes' brief's checks:
//   1. Against every bounce: the probes converged (every probe updated 256 times, every frame) against the reference of
//      every bounce (tests/gi_reference.hlsl, Paths: 1,024 paths a pixel at every fourth pixel each way); per 64 x 64
//      tile with light, ours over the reference within 10% at the median and 25% at the 10th and 90th percentiles; in
//      the darkest tenth of those tiles (by the reference) ours at most 1.5 times it at the median (a leak).
//   2. Steady: converged, then the add-on's schedule (a quarter of the finest probes a frame, an eighth of the others),
//      one frame's light against the frame before: relative RMS at most 2%, the 99.9th percentile at most 10%.
//   3. Every bounce counts: the probes converged with their own light left out at their hits (one bounce): in the darkest
//      tenth of the tiles ours (every bounce) nearer the reference than one bounce at the median. Reported with it: the
//      reference to 16 hits against the brief's 6 (the light past the sixth bounce), and one bounce against a reference
//      of one bounce (paths ended at their first hit): where ours is off already with one bounce, the pixels' reading
//      of the probes is; where only with every bounce, the probes' light at their rays' hits.
//   4. Scrolling: the camera moved 7.3 of the finest cells over 32 frames on the add-on's schedule: at the reference's
//      pixels the light steps at most 5% a frame (the 99th percentile of the pixels, the largest frame); then 256
//      frames on (64 updates of the finest probes, 32 of the others) the light within 2% of the converged light before
//      the move at the median.
//   6. Cost on Kalm, timestamps, reported per part on the add-on's schedule: the rays (and the rays without the probes'
//      light at their hits), the blend, the sampling.
// (Check 5, the composite's patch, is tests/composite_test.cpp's.)
// Probes build 7 (docs/plan.md: each texel's hysteresis from its own updates' spread), with it on: the drift no higher
// than build 6's (0.41% at the median, 0.59% in the darkest tenth's tiles); a change of light (the sun x1.5) at 90% at
// the median pixel in no more frames than build 6's; the converged light within 1% of build 6's at the median tile; the
// probes' passes at most 0.03 ms more; with --lamps, the night's drift at most 0.48%.
// Checks 1 and 3 hold on the pixels whose surface the tests' scene holds (the depth our scene gives within 1% of the
// game's), every pixel's are reported: with one chain the tests' scene held a third of the view's surfaces (found at the
// probes' build 4; --more-chains holds the whole view). Check 2 is reported on them too. Since the probes' build 5,
// checks 1 and 3 measure the light as the composite shows it (src/composite_patch.hpp, kProbes): the probes' light
// times the add-on's AO pass (the AO's radius the probes' spacing; the environment alone, as the reference) and the
// composite's multi-bounce factor; the probes' own light is reported beside it (where the 4 m probes serve, covered
// places a few metres deep are finer than they are: the AO holds that).
// probes_test <the ten paths of tests/gi_scene.hpp> [--gbv] [--images <prefix>] [--rays <a probe's rays an update>]
//   [--lift <along the normal> <toward the camera>] (spacings: probes::Settings's normal_lift and view_lift)
//   [--sample-mode <probes::Settings::sample_mode for every check: 0 the default, 1 DDGI's every probe>]
//   [--steady-pairs <n>: check 2's measure over n consecutive pairs of frames, reported (its spread between frames;
//   the checks after it then start n - 1 frames later)]
//   [--hysteresis <a texel's share of its previous value: probes::Settings's, 0.97; with each texel's own, the least>]
//   [--fixed-hysteresis: build 6's, every texel at --hysteresis (probes build 7's own is the default)]
//   [--one-bounce-diagnosis: probes build 7's checks below with one bounce (a diagnosis, not a check)]
//   [--more-chains <survey reference>[,<survey reference>...]: the frame's other environment chains
//   (tools/export_chains_f8775.sh; tests/gi_scene.hpp's more_surveys), so that the tests' scene holds the whole view;
//   the market's: tools/export_chains_f7739.sh, its other inputs as its header says]
//   [--shadow-draws <draws reference>: the shadow passes' character and prop draws in every frame too, so that the
//   TLAS holds what the game's does (tools/dump_shadow_draws_f8760.sh)]
//   [--too-near <cm>] [--behind-margin <spacings>]: probes build 8's settings (probes::Settings; 0 and 0.1 are build
//   7's rules)
//   [--ao-spacing <k>]: the AO's radius k times the probes' spacing (the add-on's ProbesAoSpacing, 1.0) wherever the
//   light is measured as the composite shows it
//   [--probes-up <cm>]: the probes placed round a point that far above the camera, the pixels, the AO and the
//   references as they are: the view's surfaces below the probes' centre as from a higher camera (probes build 9's
//   raised lattices looking down); the probes' own light is the measure then, since the AO still follows the View
//   [--light-only <prefix> [--above <name> <x0> <y0> <z> <step> <columns> <rows> <down|up[-normals]>]...]: no checks;
//   the probes converged, then their light at every pixel (<prefix>_light.bin, _ddgi.bin, _behind.bin: float4 E / pi
//   and .w), their buffers (_state.bin, _distance.bin, _irradiance.bin, the last update's _fixed_rays.bin) and what
//   placed them (_info.txt), for tools that take a pixel's light apart probe by probe (docs/recon.md, "The deck's teeth
//   offline"); each --above traces our environment on a world grid straight down or up (tests/gi_reference.hlsl,
//   Above) into _above_<name>.bin
//   --images: PFM pictures (linear RGB): <prefix>_probes.pfm (PreExposure x the probes' light), _one_bounce.pfm,
//   _every_probe.pfm (DDGI's sampling, the tests' key's mode 1), _behind.pfm (mode 2: the share of the weight behind
//   the surface, 1 white), _reference.pfm (the reference of every bounce, at every fourth pixel each way) and
//   _our_depth.pfm (the device depth our scene gives, 0 where it has nothing: against the game's depth, the pixels
//   whose surface the tests' part of Kalm holds); with --steady-pairs, _flicker.pfm (each pixel's RMS relative change
//   a frame over the pairs); _facing.pfm (the faces the camera sees: red 1 where DXR's flag calls it a front, green
//   1 an environment hit and 2 a character's or prop's, blue 1 where its winding normal faces the camera); _ao.pfm
//   (the AO with the probes' spacing, converged, the environment alone).
// With --lamps <folder> (tools/rdc_lights.py's of Kalm, captures/lights_f8775: its light draws' uniforms), the lamps'
// checks instead of the above (docs/plan.md, stage 5, "Lamps"; the tests' scene and the AO as above):
//   2. the light: Kalm at night (the sun and the sky off, its 7 lamps alone), the probes converged against the
//      reference of every bounce with the same lamps, as the composite shows it, on the tiles the lamps light (the
//      reference's light at least a hundredth of its brightest tile's): within 10% at the median, 25% at the 10th and
//      90th percentiles, the darkest tenth at most 1.5x;
//   3. the turn: the game's culling simulated (a lamp drawn while its culling sphere meets the view), the camera turned
//      180 degrees over 30 frames and back over 30 on the add-on's schedule, the probes given the kept list
//      (src/lamps.hpp): their light on those tiles within 2% of before the turn at the median (reported: the same
//      given each frame's drawn lamps alone);
//   4. the cost, by day with the sun and the sky: the probes' passes on the add-on's schedule with the 7 lamps at most
//      0.10 ms more than with none (--lamp-copies <k>: with the lamps given k times over, at most 64).
//   Lamps build 4's (docs/plan.md, "Lamps build 4"): 6. the lamp nearest the camera switched on and later off through
//   a kept list updated every frame (its marks): on the tiles it lights, 90% of the way there and back within 440
//   frames each, the other lamp-lit tiles against their A/A (as many frames, no switch); 4. the lamps given 8 times
//   over, converged with 256 rays and the hysteresis 0.995, within 2% of 8 times their light at the median tile; 5. the
//   cost with them (56) at most 0.10 ms more than none, the 7 at most 0.02 ms (each the median of 5 interleaved).
//   --images: <prefix>_night_probes.pfm (the probes' light at night as the composite shows it) and
//   _night_reference.pfm (at every fourth pixel each way), linear, unscaled.
// --gather (docs/plan.md, stage 5, "Screen probes", step 1; reported, no checks): the light gathered at the reference's
//   pixels by rays of their own, the probes for every later bounce (src/probes.hlsl, Gather: 1,024 rays a pixel, the
//   same rays every time), measured as the probes' own light is: by day on the pixels the tests' scene holds; with
//   --lamps at night on the lamp-lit tiles, as the eye takes it, and its drift (the probes' drift through it: the same
//   rays at each sample, so its own noise drops out).
//   _night_gathered.pfm with --images. --gather-hits 2: a bounce more traced before the probes take the rest.
// --screen-probes N (with --gather; docs/plan.md, stage 5, "Screen probes, the build", stage A; reported): N frames of
//   the screen probes (src/screen_probes.hpp) on the probes as they stand, their light summed, against the reference
//   and against the gather with the same hits (--gather-hits), and the share of the pixel frames the cascades took;
//   --screen-plane X their plane tolerance, --screen-no-filter their filter off, --screen-no-adaptive no adaptive probes.
//   Stage B (the temporal filter on: the converged sums above have it off): run as the add-on would (the cascades a
//   frame on its schedule, then the screen probes; 160 frames of warm-up), each pixel's light's deviation over its mean
//   over 32 frames and over 32 samples 8 frames apart (at night on the lamp-lit tiles), the light over those samples
//   against the reference, and by day each pass's GPU time with one and two traced hits. --screen-rays 32 half the
//   rays a probe; --screen-fixed-placing and --screen-fixed-rays hold the placing or the rays still (where noise
//   comes from).
// --contact N (docs/plan.md, "Build 48"; the suite runs it on Kalm): the RR form's light over N frames with the
//   environment's first hop meeting the characters and props and without: the view's light 0.95-1.0x, at least 0.1%
//   of the pixels below 0.7x (9 x 9 means: beside what stands on a surface), under 0.2% above 1.25x; with --images
//   <prefix>_contact_ratio.pfm. --floor-first-dynamic: the --floor runs with it; --floor-contact: with the characters'
//   contact too and their far field's 12 lookups (the add-on's form since build 49).
// --rr-frames <folder> <frames> [--rr-upscaler <file>] [--emissive <file>] (docs/plan.md, "Ray Reconstruction
//   offline"; no checks, the test ends after): Ray Reconstruction's input as the game gives it, a frame at a time, for
//   ../NpcMotion's rr_frames. Each frame the add-on's RR form with its installed settings (its defaults)
//   at SampleGI (the bounce cache, the pixel light into SampleGI's B with our marker, the floor; src/addon_passes.cpp,
//   AtSampleGi) and at the composite (our reflections' rays and their resolve into the SSR texture with our marker,
//   AtComposite), the composite's clone (kOurs with the specular path) on that B and SSR, and the upscaler's input (the
//   capture's TAA InputSceneColor, else the composite's own output) plus the clone's output less the game's composite's:
//   <folder>/color_NNN.bin (R16G16B16A16_FLOAT) and hit_NNN.bin (the reflections' specular hit distance, R32_FLOAT),
//   after 64 frames that warm the bounce cache and the floor, and once <folder>/characters.bin (a byte a pixel, 1 where
//   the characters and props are). --emissive: the pre-lamp SceneColor the add-on learns the
//   glowing sections from (build 37), which our reflections show. --rr-reach <code> and --rr-rays <n>: the reflections'
//   character_reach and character_rays in place of the installed 3 and 3; --rr-glossy-form <n>: the glossy parts' form
//   (reflections.hpp, glossy_form; --rr-glossy-far: 1, build 55's). --rr-fake-motion <pixels>[:<frames>][,...]: motion
//   vectors bound as the game's, every pixel moved that far to the right since the last frame on its own (the camera
//   here is still), each entry for that many written frames in turn and the last one through the warming and after the
//   schedule, e.g. 6:16,0:48 (moving, then still): the glossy form by motion (OwnMotion: all the way below 1.5 pixels,
//   build 55's form from 3, build 59) and its hold (HeldMotion, build 58); each written frame's line of the glossy
//   parts' own motion and form (reflections::DescribeMotion, the add-on's GlossyMotionLog).
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "composite_patch.hpp"
#include "compute.hpp"
#include "gi.hpp"
#include "ao_trace.hpp"
#include "gi_scene.hpp"
#include "lamps.hpp"
#include "kGiAbove.h"
#include "kGiFacing.h"
#include "kGiFactor.h"
#include "kGiFurnace.h"
#include "kGiOurDepth.h"
#include "kGiPaths.h"
#include "kGiPathsLong.h"
#include "kGiPathsOne.h"
#include "kGiSpecular.h"
#include "kProbeGather.h"
#include "kReflectAlong.h"
#include "kReflectTrace.h"
#include "kReflectTrace2.h"
#include "kProbeGather2.h"
#include "kSectionFinalize.h"
#include "probes.hpp"
#include "probes_test.hpp"
#include "reflections.hpp"
#include "screen_pass.hpp"
#include "screen_probes.hpp"
#include "view_layout.h"

namespace {

using ff7rt::probes_test::Fitting;
using ff7rt::probes_test::kRefDispatches;
using ff7rt::probes_test::kRefSamples;
using ff7rt::probes_test::kStep;
using ff7rt::probes_test::kTileFloor;
using ff7rt::probes_test::Luminance;
using ff7rt::probes_test::Percentile;
using ff7rt::probes_test::ScreenSteadiness;
using ff7rt::probes_test::Tile;
using ff7rt::probes_test::WritePfm;

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 11) {
    std::printf("usage: probes_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw> "
                "<G-buffer B raw> <composite manifest> <SampleGI manifest> <sun's DeferredLightUniforms> "
                "<dxc folder> [--gbv] [--images <prefix>]\n");
    return 2;
  }
  bool gbv = false;
  bool rr_only = false;  // --rr-only: run only the RR pixel/contact/bounce-cache checks (parallelized in run_tests.sh)
  std::string images;
  uint32_t rays = ff7rt::probes::Settings{}.rays;
  float lift[2] = {ff7rt::probes::Settings{}.normal_lift, ff7rt::probes::Settings{}.view_lift};
  uint32_t sample_mode = 0, steady_pairs = 1;
  float hysteresis = ff7rt::probes::Settings{}.hysteresis;
  std::vector<std::string> more_chains;
  // --shadow-draws <draws reference>: the shadow passes' draws in every frame too (tests/gi_scene.hpp), as in game.
  std::string shadow_draws;
  std::string lamps_dir;  // --lamps: the lamps' checks
  // --day-lamps <folder>: the lamps of tools/rdc_lights.py's folder given to every pass by day as the add-on gives
  // them (the nearest lamps::kMaxLamps), the probes', the reflections' and the references' (docs/plan.md, stage 6,
  // "Reflections indoors": capture 9367's lamp-lit room); without it the day has no lamps.
  std::string day_lamps_dir;
  uint32_t lamp_copies = 1;  // --lamp-copies <k>: check 4's cost with the lamps given k times (at most 64)
  // --gone-lamps <k> (build 45): the day's lamps given with k copies of each gone beside them (no colour, marked, 3 m
  // over), as the kept list gives the lamps lately gone (session 79: 180 beside 219 after a short walk at The Hold's
  // bar); --gone-live: those copies with a colour of 1e-20 instead, live in the grid as every lamp was before build 45.
  uint32_t gone_lamps = 0;
  bool gone_live = false;
  bool adaptive = ff7rt::probes::Settings{}.adaptive_hysteresis;  // --fixed-hysteresis: build 6's
  bool one_bounce_diagnosis = false;  // --one-bounce-diagnosis: probes build 7's checks with one bounce (a diagnosis)
  bool gather = false;  // --gather: the screen probes' brief's step 1, reported beside the probes' own light
  int gather_hits = 1;  // --gather-hits 2: a bounce more traced before the probes take the rest
  uint32_t screen_frames = 0;  // --screen-probes N: the screen probes' stage A over N frames (needs --gather)
  // --pixel-light N: the RR form of the ambient light ("Every effect as NVIDIA intends", docs/plan.md, stage 6): each
  // pixel's own ray a frame (probes.hlsl, PixelLight) over N frames against the reference, then its independence.
  uint32_t pixel_frames = 0;
  uint32_t pixel_hits = 2;  // --pixel-light-hits 1: its rays with one traced hit
  // --bounce-cache: the bounce cache (bounce_cache.hlsli, docs/plan.md "The indoor cost") in the RR form's rays (the
  // pixel light's and the reflections'), its update each frame, 64 frames of it before each measured run.
  bool bounce_cache = false;
  // --pixel-lag (with --pixel-light, the day's lamps): the RR form's ambient light as the game runs it (the probes'
  // update, the cache's, the pixels' rays each frame) settled with the lamps, then the lamps switched off: the view's
  // mean light over the next 32 frames against its level once settled without them (docs/plan.md "The indoor cost",
  // check 3). The lamps back on after.
  bool pixel_lag = false;
  // --restir N: ReSTIR GI for the RR form's ambient light (docs/plan.md, stage 6, "ReSTIR GI for the RR form"), its
  // steps over N frames each (no reuse, temporal, temporal and spatial, without the permutation), against the RR form.
  uint32_t restir_frames = 0;
  // --restir-long N: instead of the steps, step A and step C as the game runs them: N frames from a fresh buffer, then
  // 32 more on the same history (the game's halos round its lamps grew over hundreds of frames, session 52); with
  // --restir-dump <prefix> the first of those 32 frames as <prefix>_<step>.pfm.
  uint32_t restir_long = 0;
  // --restir-trace N: step C from a fresh buffer, frame by frame up to N: the first frame where a reservoir's light x W
  // passes 1e6 and its pixel, then the run again with that pixel's reservoirs (after the temporal step, after the
  // spatial) over the 40 frames before it.
  uint32_t restir_trace = 0;
  // --pixel-tag N: what the RR form's fireflies are (docs/plan.md, stage 6, session 53): each pixel's one ray (two
  // traced hits) over N frames for each pixel's mean, then the same frames again: a pixel past 10x its 64 px tile's mean
  // is a flare, counted by what brought most of its light (the sun, the lamps, the sky, the cascades; the hit) and for
  // the lamps how far the brightest lamp was; the characters and props apart from the environment.
  uint32_t pixel_tag = 0;
  // --character-flares N (session 73, The Hold's bar: dots on a bellhop's face): the RR form's ambient light as the add-on
  // runs it (two traced hits, 4 character rays, reach code 3, the floor) into B after SampleGI, 32 frames to settle then
  // N read one by one; on the characters' and props' pixels (skin apart: shading model 3) each pixel frame against the
  // pixel's own median over the N: the share past 2x, 4x and 8x, the light past 4x carries, and each pixel's noise; then
  // the same with each ray its own white noise (the rays before session 73's spread), the hits' lamps off, their sun
  // off, the sky off, the floor off and the far field off (which term the dots come from); then build 41's open
  // directions apart (8-16 directions, 2-3 rays; session 74, the faces blotched in motion). Every 16th environment pixel
  // is reported too (what RR keeps history of), and each variant's pixel light pass timed (timestamps), its second
  // dispatch (the characters' and detail pixels' own, PixelLightExtra) apart as the add-on's log gives it.
  // With --images <prefix>: <prefix>_flares_<variant>.pfm, each pixel's share of frames past 4x its median (white 1),
  // and _spread_<variant>.pfm, its noise (its spread over the frames over its mean).
  uint32_t character_flares = 0;
  // --flares-only a,b,...: the variants of --character-flares by their files' names alone (build 49's measurements).
  std::string flares_only;
  // --guided N: the RR form's guided rays (docs/plan.md, stage 6, "Rays guided by the last frame's rays") against the
  // plain rays, two traced hits: over N frames against the reference (check 1), then 64 frames after 16 for the guides:
  // each frame's noise (check 2), the light the flares carry (a pixel frame past 10x its tile's mean), the noise's
  // correlations (check 3), and the cost (check 4).
  uint32_t guided_frames = 0;
  // --bake: the game's bake (B after SampleGI, as the capture holds it) over the path-traced reference (pre-exposed),
  // per 64 px tile at the reference's pixels: what light the bake holds that the reference's scene does not (session 50:
  // 3.60x in the lamp-lit hall; the lamps off screen, docs/plan.md, stage 6, "The lamps off screen").
  bool bake = false;
  // --floor N: the bake's level, our shape (docs/plan.md, stage 6): the RR form's light into B after SampleGI, without
  // and with the bake's floor (probes::RecordFloor), over N frames (the first 64 the floor settling); the mean B against
  // the bake per 64 px tile, and the floor's cells (smooth: the change to a neighbour against its level).
  uint32_t floor_frames = 0;
  uint32_t floor_reach = 3;  // --floor-reach CODE: the characters' far field in the --floor runs, as the add-on's default
  uint32_t floor_character_rays = 0;  // --floor-character-rays N: the characters' rays in the --floor runs (0: one)
  // --floor-details: the detail pixels as the characters in the --floor runs (1); --floor-details-mask: and B shows
  // which pixels (1000 a detail pixel, 500 a character's, 0 the rest: 3).
  uint32_t floor_details = 0, floor_first_dynamic = 0, contact_frames = 0;
  uint32_t character_rays = 4;  // --character-rays N: the third mode of --guided, plain rays with N on the characters
  uint32_t character_reach = 0;  // --character-reach CODE: a fourth mode, the characters' far field from the cascades
  std::string restir_dump;
  float screen_plane = 0;      // --screen-plane X: their plane tolerance's share of the distance (0: the default)
  bool screen_filter = true;   // --screen-no-filter: their harmonics not averaged with their neighbours'
  bool screen_adaptive = true; // --screen-no-adaptive: no adaptive probes
  bool screen_fixed_placing = false, screen_fixed_rays = false;  // --screen-fixed-placing, --screen-fixed-rays (stage B)
  uint32_t screen_rays = 64;  // --screen-rays 32: half the rays a probe (stage B, the cost)
  uint32_t screen_cap = 0;     // --screen-cap 0-3: the temporal filter's outlier cap, 3, 4, 6 spreads or none
  bool screen_filter_adaptive = true;  // --screen-no-adaptive-filter: the adaptive probes not filtered
  int screen_trace_skip = -1;  // --screen-trace-skip 0-15: the rays' pass with parts skipped (screen_probes.hpp)
  uint32_t screen_hit_lookup = 0;  // --screen-hit-lookup 0-3 (with --screen-trace-skip 0): screen_probes.hpp
  bool screen_diagnosis = false;  // --screen-scroll-floor: the screen probes' scroll measure's floor (a diagnosis)
  uint32_t screen_frame_base = 0;  // --screen-frame-base N: the screen probes' stage A and B frames from N on (another draw)
  std::string screen_dump;  // --screen-noise-dump <prefix>: stage B's noise a pixel beside the history, by day and at night
  std::string specular_reference;  // --specular-reference <prefix>: stage 6's reference alone (the test ends after)
  std::string reflections;  // --reflections <prefix>: stage 6's reflections offline, written for the comparison
  std::string sword_test;   // --sword-test <prefix>: RR reflections on characters & metallic sword (ends after)
  std::string emissive_bin; // --emissive <target_before.bin>: pre-lamp R16G16B16A16F SceneColor for emissive learning
  std::string emissive_test;// --emissive-test <prefix>: emissive reflections sweep + Cloud sword + cost (ends after)
  bool rr_profile = false;  // --rr-profile: interleaved GPU cost breakdown of RR PixelLight & Reflections (ends after)
  std::string rr_frames;      // --rr-frames <folder> <frames>: Ray Reconstruction's input a frame (the header; ends after)
  uint32_t rr_frame_count = 0;
  bool pt_frames = false;     // --pt-frames: run live PathIndirect + ReflectRrOut instead of Hybrid PixelLight + ReflectRr
  std::string rr_upscaler;    // --rr-upscaler <file>: the capture's upscaler input, our light's change added to it
  uint32_t rr_reflect_reach = 3;  // --rr-reach <code>: the reflections' character_reach there (0: all the way)
  uint32_t rr_reflect_rays = 3;   // --rr-rays <n>: their character_rays
  uint32_t rr_glossy_form = 0;    // --rr-glossy-form <n> (--rr-glossy-far: 1, build 55's form): the glossy parts' form
  // --rr-fake-motion <pixels>[:<frames>][,<pixels>:<frames>...]: motion vectors bound, every pixel moving that far, for
  // that many written frames in turn (the warming and the frames past the schedule's end: its last entry)
  std::vector<std::pair<float, uint32_t>> rr_fake_motion;
  bool screen_along = false;  // the screen probes' light toward the reflection (set by --reflections' step A)
  // --sky <r> <g> <b>: the sky (nits) seeded in place of the calibration's, e.g. one the add-on fitted to the bake in
  // game (its ini's LastSky): the views' calibration finds no votes, and the default first sky is midday's.
  float sky_given[3] = {};
  bool sky_from_args = false;
  std::string light_only;  // --light-only <prefix>: the converged probes' light and buffers written, no checks
  // With --light-only, --above <name> <x0> <y0> <z> <step> <columns> <rows> <down|up[-normals]>: our environment on a
  // grid in world cm, a vertical ray per point (tests/gi_reference.hlsl, Above), into <prefix>_above_<name>.bin (float4
  // a point: the hit's z, then its faces' flags, normal z and instance, or with -normals its normal).
  struct AboveGrid {
    std::string name;
    float x0, y0, z, step;
    uint32_t columns, rows, up;
  };
  std::vector<AboveGrid> above;
  // For experiments (the header's): probes build 8's settings (--too-near, --behind-margin), the AO's radius
  // (--ao-spacing), the probes' centre raised (--probes-up, below at the camera).
  ff7rt::probes::Settings build8;
  float ao_spacing = 1.0f;
  float probes_up = 0.0f;
  for (int i = 11; i < argc; ++i) {
    if (std::string(argv[i]) == "--light-only" && i + 1 < argc) light_only = argv[++i];
    if (std::string(argv[i]) == "--probes-up" && i + 1 < argc) probes_up = static_cast<float>(std::atof(argv[++i]));
    if (std::string(argv[i]) == "--ao-spacing" && i + 1 < argc) ao_spacing = static_cast<float>(std::atof(argv[++i]));
    if (std::string(argv[i]) == "--too-near" && i + 1 < argc) build8.too_near = static_cast<float>(std::atof(argv[++i]));
    if (std::string(argv[i]) == "--behind-margin" && i + 1 < argc)
      build8.behind_margin = static_cast<float>(std::atof(argv[++i]));
    if (std::string(argv[i]) == "--above" && i + 8 < argc) {
      AboveGrid g;
      g.name = argv[i + 1];
      g.x0 = static_cast<float>(std::atof(argv[i + 2]));
      g.y0 = static_cast<float>(std::atof(argv[i + 3]));
      g.z = static_cast<float>(std::atof(argv[i + 4]));
      g.step = static_cast<float>(std::atof(argv[i + 5]));
      g.columns = static_cast<uint32_t>(std::atoi(argv[i + 6]));
      g.rows = static_cast<uint32_t>(std::atoi(argv[i + 7]));
      const std::string how = argv[i + 8];  // down, up, down-normals or up-normals (Above's seed bits)
      g.up = (how.rfind("up", 0) == 0 ? 1u : 0u) | (how.find("normals") != std::string::npos ? 2u : 0u);
      above.push_back(g);
      i += 8;
    }
    if (std::string(argv[i]) == "--lamps" && i + 1 < argc) lamps_dir = argv[++i];
    if (std::string(argv[i]) == "--day-lamps" && i + 1 < argc) day_lamps_dir = argv[++i];
    // --lamps-system-memory (build 46): the lamps' ring in system memory, as before build 46, for its cost;
    // --lamps-copied (build 65): copied into video memory, as on a PC without a GPU upload heap.
    if (std::string(argv[i]) == "--lamps-system-memory") ff7rt::probes::SetLampsMemory(ff7rt::probes::LampsMemory::kSystem);
    if (std::string(argv[i]) == "--lamps-copied") ff7rt::probes::SetLampsMemory(ff7rt::probes::LampsMemory::kCopied);
    if (std::string(argv[i]) == "--lamp-copies" && i + 1 < argc)
      lamp_copies = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--gone-lamps" && i + 1 < argc)
      gone_lamps = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--gone-live") gone_live = true;
    if (std::string(argv[i]) == "--fixed-hysteresis") adaptive = false;
    if (std::string(argv[i]) == "--one-bounce-diagnosis") one_bounce_diagnosis = true;
    if (std::string(argv[i]) == "--gather") gather = true;
    if (std::string(argv[i]) == "--screen-fixed-placing") screen_fixed_placing = true;
    if (std::string(argv[i]) == "--screen-fixed-rays") screen_fixed_rays = true;
    if (std::string(argv[i]) == "--screen-rays" && i + 1 < argc) screen_rays = static_cast<uint32_t>(std::atoi(argv[++i]));
    if (std::string(argv[i]) == "--screen-cap" && i + 1 < argc) screen_cap = static_cast<uint32_t>(std::atoi(argv[++i]));
    if (std::string(argv[i]) == "--screen-no-adaptive-filter") screen_filter_adaptive = false;
    if (std::string(argv[i]) == "--screen-trace-skip" && i + 1 < argc) screen_trace_skip = std::atoi(argv[++i]);
    if (std::string(argv[i]) == "--screen-hit-lookup" && i + 1 < argc) screen_hit_lookup = static_cast<uint32_t>(std::atoi(argv[++i]));
    if (std::string(argv[i]) == "--screen-scroll-floor") screen_diagnosis = true;
    if (std::string(argv[i]) == "--screen-frame-base" && i + 1 < argc) screen_frame_base = static_cast<uint32_t>(std::atoi(argv[++i]));
    if (std::string(argv[i]) == "--screen-noise-dump" && i + 1 < argc) screen_dump = argv[++i];
    if (std::string(argv[i]) == "--specular-reference" && i + 1 < argc) specular_reference = argv[++i];
    if (std::string(argv[i]) == "--reflections" && i + 1 < argc) reflections = argv[++i];
    if (std::string(argv[i]) == "--sword-test" && i + 1 < argc) sword_test = argv[++i];
    if (std::string(argv[i]) == "--emissive" && i + 1 < argc) emissive_bin = argv[++i];
    if (std::string(argv[i]) == "--emissive-test" && i + 1 < argc) emissive_test = argv[++i];
    if (std::string(argv[i]) == "--rr-profile") rr_profile = true;
    if (std::string(argv[i]) == "--rr-frames" && i + 2 < argc) {
      rr_frames = argv[++i];
      rr_frame_count = static_cast<uint32_t>(std::atoi(argv[++i]));
    }
    if (std::string(argv[i]) == "--pt-frames") pt_frames = true;
    if (std::string(argv[i]) == "--rr-upscaler" && i + 1 < argc) rr_upscaler = argv[++i];
    if (std::string(argv[i]) == "--rr-reach" && i + 1 < argc) rr_reflect_reach = static_cast<uint32_t>(std::atoi(argv[++i]));
    if (std::string(argv[i]) == "--rr-rays" && i + 1 < argc) rr_reflect_rays = static_cast<uint32_t>(std::atoi(argv[++i]));
    if (std::string(argv[i]) == "--rr-glossy-far") rr_glossy_form = 1;
    if (std::string(argv[i]) == "--rr-glossy-form" && i + 1 < argc)
      rr_glossy_form = static_cast<uint32_t>(std::atoi(argv[++i]));
    if (std::string(argv[i]) == "--rr-fake-motion" && i + 1 < argc) {
      for (const char* p = argv[++i]; *p != '\0';) {
        char* end = nullptr;
        const float px = std::strtof(p, &end);
        uint32_t frames = 0;
        if (*end == ':') frames = static_cast<uint32_t>(std::strtoul(end + 1, &end, 10));
        rr_fake_motion.emplace_back(px, frames);
        p = *end == ',' ? end + 1 : end + std::strlen(end);
      }
    }
    if (std::string(argv[i]) == "--sky" && i + 3 < argc) {
      for (float& c : sky_given) c = static_cast<float>(std::atof(argv[++i]));
      sky_from_args = true;
    }
    if (std::string(argv[i]) == "--restir" && i + 1 < argc)
      restir_frames = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--restir-long" && i + 1 < argc)
      restir_long = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--restir-dump" && i + 1 < argc) restir_dump = argv[++i];
    if (std::string(argv[i]) == "--character-reach" && i + 1 < argc)
      character_reach = static_cast<uint32_t>(std::clamp(std::atoi(argv[++i]), 0, 7));
    if (std::string(argv[i]) == "--character-rays" && i + 1 < argc)
      character_rays = static_cast<uint32_t>(std::clamp(std::atoi(argv[++i]), 1, 127));
    if (std::string(argv[i]) == "--bake") bake = true;
    if (std::string(argv[i]) == "--floor-details") floor_details |= 1;
    // The RR form's first hop meeting the characters and props too (RecordPixelLight's details bit 26).
    if (std::string(argv[i]) == "--floor-first-dynamic") floor_first_dynamic = 1u << 26;
    // --floor-contact: the --floor runs as the add-on runs them since build 49 (both contacts, the characters' far
    // field's 12 lookups).
    if (std::string(argv[i]) == "--floor-contact") floor_first_dynamic = 3u << 26 | 3u << 22;
    // --contact N: the RR form's light over N frames with and without it (build 48's contact shading).
    if (std::string(argv[i]) == "--contact" && i + 1 < argc)
      contact_frames = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--floor-details-mask") floor_details |= 3;
    if (std::string(argv[i]) == "--floor-detail-normal" && i + 1 < argc)  // the threshold's cosine, e.g. 0.97
      floor_details = (floor_details & 3u) |
                      (static_cast<uint32_t>(std::clamp(std::atof(argv[++i]) * 255.0 + 0.5, 1.0, 255.0)) << 8);
    if (std::string(argv[i]) == "--floor-character-rays" && i + 1 < argc)
      floor_character_rays = static_cast<uint32_t>(std::clamp(std::atoi(argv[++i]), 0, 15));
    if (std::string(argv[i]) == "--floor-reach" && i + 1 < argc)
      floor_reach = static_cast<uint32_t>(std::clamp(std::atoi(argv[++i]), 0, 7));
    if (std::string(argv[i]) == "--floor" && i + 1 < argc)
      floor_frames = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--guided" && i + 1 < argc)
      guided_frames = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--pixel-tag" && i + 1 < argc)
      pixel_tag = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--character-flares" && i + 1 < argc)
      character_flares = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--flares-only" && i + 1 < argc) flares_only = "," + std::string(argv[++i]) + ",";
    if (std::string(argv[i]) == "--restir-trace" && i + 1 < argc)
      restir_trace = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--pixel-light-hits" && i + 1 < argc)
      pixel_hits = static_cast<uint32_t>(std::clamp(std::atoi(argv[++i]), 1, 2));
    if (std::string(argv[i]) == "--bounce-cache") bounce_cache = true;
    if (std::string(argv[i]) == "--pixel-lag") pixel_lag = true;
    if (std::string(argv[i]) == "--pixel-light" && i + 1 < argc)
      pixel_frames = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--screen-probes" && i + 1 < argc)
      screen_frames = static_cast<uint32_t>(std::max(0, std::atoi(argv[++i])));
    if (std::string(argv[i]) == "--screen-plane" && i + 1 < argc)
      screen_plane = static_cast<float>(std::atof(argv[++i]));
    if (std::string(argv[i]) == "--screen-no-filter") screen_filter = false;
    if (std::string(argv[i]) == "--screen-no-adaptive") screen_adaptive = false;
    if (std::string(argv[i]) == "--gather-hits" && i + 1 < argc) gather_hits = std::clamp(std::atoi(argv[++i]), 1, 2);
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--rr-only") rr_only = true;
    if (std::string(argv[i]) == "--images" && i + 1 < argc) images = argv[++i];
    if (std::string(argv[i]) == "--rays" && i + 1 < argc)
      rays = std::clamp(static_cast<uint32_t>(std::atoi(argv[++i])), 1u, ff7rt::probes::kMaxRays);
    if (std::string(argv[i]) == "--hysteresis" && i + 1 < argc)
      hysteresis = std::clamp(static_cast<float>(std::atof(argv[++i])), 0.5f, 0.999f);
    if (std::string(argv[i]) == "--more-chains" && i + 1 < argc) {
      std::string list = argv[++i];
      for (size_t at = 0; at <= list.size();) {
        const size_t comma = std::min(list.find(',', at), list.size());
        if (comma > at) more_chains.push_back(list.substr(at, comma - at));
        at = comma + 1;
      }
    }
    if (std::string(argv[i]) == "--shadow-draws" && i + 1 < argc) shadow_draws = argv[++i];
    if (std::string(argv[i]) == "--steady-pairs" && i + 1 < argc)
      steady_pairs = std::clamp(static_cast<uint32_t>(std::atoi(argv[++i])), 1u, 256u);
    if (std::string(argv[i]) == "--sample-mode" && i + 1 < argc)
      sample_mode = std::min(static_cast<uint32_t>(std::atoi(argv[++i])), 1u);
    if (std::string(argv[i]) == "--lift" && i + 2 < argc) {
      lift[0] = static_cast<float>(std::atof(argv[++i]));
      lift[1] = static_cast<float>(std::atof(argv[++i]));
    }
  }
  ff7rt::test::GiScene scene;
  scene.more_surveys = more_chains;
  scene.shadow_draws = shadow_draws;
  if (const int setup = scene.Open(argv + 1, gbv); setup != 0) return setup;
  ff7rt::test::Gpu& gpu = scene.kalm.gpu;
  ff7rt::test::Checks& check = scene.kalm.check;
  const uint32_t width = scene.width, height = scene.height;
  const size_t pixels = scene.pixels;
  ff7rt::test::DispatchHarness& sample = scene.sample;
  // The scene's inputs with our heap's depth and G-buffers (the sampling's; every pass of ours binds the heap first).
  ff7rt::gi::LightInputs in = scene.in;
  in.depth = scene.Slot(0);
  in.gbuffer_a = scene.Slot(1);
  in.gbuffer_b = scene.Slot(2);
  std::string error;

  // The sky as the add-on fits it to the bake: 64 frames of its calibration and level after SampleGI.
  uint32_t pd = 0, sd = 0, pa = 0, sa = 0, pb = 0, sb = 0, pu = 0, su = 0;
  const bool found = sample.SlotOf("srv", 3, 0, &pd, &sd) && sample.SlotOf("srv", 0, 0, &pa, &sa) &&
                     sample.SlotOf("srv", 1, 0, &pb, &sb) && sample.SlotOf("uav", 1, 0, &pu, &su) &&
                     sample.CbvAddress(1, 0) != 0;
  check(found, "SampleGI's depth, G-buffers, B or View not where they were");
  if (!found) return 1;
  ff7rt::gi::LightInputs game_in = in;
  game_in.depth = sample.SlotHandle(pd, sd);
  game_in.gbuffer_a = sample.SlotHandle(pa, sa);
  game_in.gbuffer_b = sample.SlotHandle(pb, sb);
  game_in.b = sample.SlotHandle(pu, su);
  game_in.view = sample.CbvAddress(1, 0);
  game_in.dt = 1.0f / 60;
  game_in.rays = 1;
  // A frame of the sky's pass after SampleGI, as the add-on's block runs it (the calibration and the level).
  const auto sky_frame = [&](uint32_t f) {
    std::vector<uint8_t> ignored;
    game_in.frame = f;
    if (!sample.Run(sample.shader(), &ignored, &error, [&](ID3D12GraphicsCommandList* list) {
          ff7rt::gi::LightInputs block = game_in;
          ff7rt::gi::RecordSky(list, block, ff7rt::gi::LevelSettings{});
          ff7rt::gi::RecordEnd(list, block);
        })) {
      std::printf("SampleGI and the sky: %s\n", error.c_str());
      return false;
    }
    return true;
  };
  const auto fit_sky = [&]() {
    for (uint32_t f = 0; f < 64; ++f)
      if (!sky_frame(f)) return false;
    return true;
  };
  // An enclosed view gives the calibration no votes (gi.hlsl: a vote needs 80% of its rays to see the sky; Kalm's whole
  // view, --more-chains, has no such pixel): the sky is then seeded as the add-on seeds it from the ini's LastSky, here
  // with the level it holds (its default first sky), update count 1. The probes and the references share it.
  bool sky_seeded = false;
  const auto seed_if_unfitted = [&]() {
    const std::vector<uint32_t> w = gpu.ReadArray<uint32_t>(ff7rt::gi::LevelBuffer(), 4);
    if (w[3] != 0) return true;
    float rgb[3];
    memcpy(rgb, w.data(), 12);
    ff7rt::gi::SeedSky(rgb);
    sky_seeded = true;
    return sky_frame(0);
  };
  if (!fit_sky() || !seed_if_unfitted()) return 1;
  if (sky_from_args) {
    ff7rt::gi::SeedSky(sky_given);
    if (!sky_frame(0)) return 1;
  }
  const std::vector<float> sky_words = gpu.ReadArray<float>(ff7rt::gi::LevelBuffer(), 3);
  const float sky[3] = {sky_words[0], sky_words[1], sky_words[2]};
  std::printf("the sky: %.0f %.0f %.0f nits%s\n", sky[0], sky[1], sky[2],
              sky_from_args ? " (given by --sky)"
              : sky_seeded  ? " (the calibration found no votes in 64 frames: seeded with it, as LastSky seeds it)"
                            : "");

  // The camera's world point: the View's translated world camera origin less its PreViewTranslation.
  const std::vector<uint8_t> view = ff7rt::test::ReadFile(argv[3]);
  float camera[3] = {}, pre[3] = {}, translated_camera[3] = {};
  if (view.size() >= FF7RT_VIEW_STATE_FRAME_INDEX) {
    memcpy(pre, view.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
    memcpy(translated_camera, view.data() + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, 12);
  }
  for (int a = 0; a < 3; ++a) camera[a] = translated_camera[a] - pre[a];
  std::printf("the camera: %.0f %.0f %.0f cm (world)\n", camera[0], camera[1], camera[2]);
  // --probes-up <cm>: the probes placed round a point that far above the camera (the pixels, the AO and the references
  // as they are): the view's surfaces then lie below the probes' centre as from a camera that much higher (probes
  // build 9's raised lattices, looking down). The probes' own light is the measure then (the AO follows the View).
  if (probes_up != 0) {
    camera[2] += probes_up;
    std::printf("the probes placed round %.0f %.0f %.0f cm (--probes-up %.0f)\n", camera[0], camera[1], camera[2],
                probes_up);
  }

  // The tests' passes (tests/gi_reference.hlsl): their root signature, the reference of every bounce, the faces the
  // camera sees.
  D3D12_DESCRIPTOR_RANGE1 textures = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0,
                                      D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&textures)};
  for (UINT t = 3; t <= 10; ++t) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  constexpr UINT kTestConstants = ff7rt::gi::kLightConstants + 7;  // ... + 6: lamp_count (PATHS)
  params.push_back(ff7rt::compute::RootConstants(0, 99, kTestConstants));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 12, 0, none));  // the lamps (PATHS)
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 13, 0, none));  // G-buffer C (SPECULAR)
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 14, 0, none));  // E's table (SPECULAR)
  ID3D12RootSignature* test_root = ff7rt::compute::MakeRootSignature(gpu.device, params, "the paths'", &error);
  const auto pso = [&](const void* code, size_t size, const char* name) {
    return test_root == nullptr ? nullptr : ff7rt::compute::MakePipeline(gpu.device, test_root, code, size, name, &error);
  };
  ID3D12PipelineState* paths_pso = pso(kGiPaths, sizeof(kGiPaths), "the reference of every bounce");
  ID3D12PipelineState* paths_long_pso = pso(kGiPathsLong, sizeof(kGiPathsLong), "the reference to 16 hits");
  ID3D12PipelineState* paths_one_pso = pso(kGiPathsOne, sizeof(kGiPathsOne), "the reference of one bounce");
  ID3D12PipelineState* facing_pso = pso(kGiFacing, sizeof(kGiFacing), "the faces the camera sees");
  ID3D12PipelineState* our_depth_pso = pso(kGiOurDepth, sizeof(kGiOurDepth), "the depth our scene gives");
  ID3D12PipelineState* above_pso = pso(kGiAbove, sizeof(kGiAbove), "our environment on a grid");
  if (paths_pso == nullptr || paths_long_pso == nullptr || paths_one_pso == nullptr || facing_pso == nullptr ||
      our_depth_pso == nullptr || above_pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  // The lamps the probes (lamp_address, lamp_count: probes::UploadLamps's) and the reference (ref_lamp_*) light by
  // (none but in the lamps' checks).
  D3D12_GPU_VIRTUAL_ADDRESS lamp_address = 0, ref_lamp_address = 0;
  // The specular reference's G-buffer C and E's table (none: placeholders).
  D3D12_GPU_VIRTUAL_ADDRESS gbuffer_c_address = 0, e_table_address = 0;
  uint32_t lamp_count = 0, ref_lamp_count = 0;
  // The lamps of a folder of tools/rdc_lights.py's: every light draw's that makes a lamp, once (the translucency
  // volume's draws repeat the radial draws' lights; the sun's makes none).
  const auto load_lamps = [](const std::string& dir) {
    std::vector<ff7rt::lamps::Lamp> lamps;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
      if (entry.path().filename().string().rfind("uniforms_e", 0) != 0) continue;
      const std::vector<uint8_t> bytes = ff7rt::test::ReadFile(entry.path());
      ff7rt::lamps::GameUniforms u = {};
      ff7rt::lamps::Lamp lamp;
      if (bytes.size() != sizeof(u)) continue;
      memcpy(&u, bytes.data(), sizeof(u));
      if (!ff7rt::lamps::FromUniforms(u, &lamp)) continue;
      if (std::none_of(lamps.begin(), lamps.end(), [&](const auto& l) { return ff7rt::lamps::SameLight(l, lamp); }))
        lamps.push_back(lamp);
    }
    return lamps;
  };
  // The tests' passes' bindings: `target` u1, after Light's constants the reference's own (the sky's colour).
  // `sky_words`: the three words after `seed` when not the sky's colour (Above's grid corner).
  const auto bind_test = [&](ID3D12GraphicsCommandList* list, ID3D12PipelineState* state, ID3D12Resource* target,
                             const ff7rt::gi::LightInputs& li, uint32_t step, uint32_t ref_pitch, uint32_t seed,
                             const float* sky_words = nullptr) {
    list->SetDescriptorHeaps(1, &scene.heap);
    list->SetComputeRootSignature(test_root);
    list->SetPipelineState(state);
    list->SetComputeRootDescriptorTable(0, scene.Slot(0));
    const D3D12_GPU_VIRTUAL_ADDRESS views[8] = {li.tlas,         li.records,        li.uv_soup, li.masks,
                                                li.albedo_records, li.albedo_tiles, li.section_albedo, li.soup};
    for (UINT i = 0; i < 8; ++i) list->SetComputeRootShaderResourceView(1 + i, views[i]);
    list->SetComputeRootUnorderedAccessView(9, target->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(10, li.view);
    static_assert((ff7rt::gi::kLightConstants + 3) % 4 == 0, "the reference's sky_color must start a 16-byte row");
    uint32_t constants[kTestConstants] = {};
    ff7rt::gi::PackLightConstants(li, constants);
    constants[ff7rt::gi::kLightConstants] = step;
    constants[ff7rt::gi::kLightConstants + 1] = ref_pitch;
    constants[ff7rt::gi::kLightConstants + 2] = seed;
    memcpy(&constants[ff7rt::gi::kLightConstants + 3], sky_words != nullptr ? sky_words : sky, 12);
    constants[ff7rt::gi::kLightConstants + 6] = ref_lamp_address != 0 ? ref_lamp_count : 0;
    list->SetComputeRoot32BitConstants(11, kTestConstants, constants, 0);
    list->SetComputeRootShaderResourceView(12, ref_lamp_address != 0 ? ref_lamp_address : li.records);
    list->SetComputeRootShaderResourceView(13, gbuffer_c_address != 0 ? gbuffer_c_address : li.records);
    list->SetComputeRootShaderResourceView(14, e_table_address != 0 ? e_table_address : li.records);
  };

  std::vector<float> facing;  // kept for --images
  // The faces the camera sees, of our environment (an outside each): what DXR's front-face flag calls them, with the
  // instance mirroring or not, and where the triangle's winding normal faces the camera. The probes tell inside from
  // outside by the faces their rays meet (probes.hlsl, Trace), so the flag must call these fronts.
  {
    ID3D12Resource* faces = gpu.Uav(pixels * 16);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      bind_test(list, facing_pso, faces, in, 0, 0, 0);
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
    const std::vector<float> f = gpu.ReadArray<float>(faces, pixels * 4);
    faces->Release();
    facing.assign(pixels * 3, 0.0f);
    for (size_t p = 0; p < pixels; ++p) {
      facing[p * 3] = f[p * 4];
      facing[p * 3 + 1] = f[p * 4 + 3];
      facing[p * 3 + 2] = f[p * 4 + 2];
    }
    size_t hits[2] = {}, fronts[2] = {}, wound[2] = {}, winding[2] = {};  // [mirrored]; wound: in the soup
    size_t moving_hits[2] = {}, moving_fronts[2] = {};       // characters' and props'
    for (size_t p = 0; p < pixels; ++p) {
      const int mirrored = f[p * 4 + 1] > 0 ? 1 : 0;
      if (f[p * 4 + 3] == 2) {
        ++moving_hits[mirrored];
        moving_fronts[mirrored] += f[p * 4] > 0;
        continue;
      }
      if (f[p * 4 + 3] != 1) continue;
      ++hits[mirrored];
      fronts[mirrored] += f[p * 4] > 0;
      if (f[p * 4 + 2] >= 0) {
        ++wound[mirrored];
        winding[mirrored] += f[p * 4 + 2] > 0;
      }
    }
    const auto share = [](size_t a, size_t b) { return b == 0 ? 0.0 : 100.0 * static_cast<double>(a) / b; };
    std::printf("faces the camera sees of our environment: %zu pixels on instances not mirrored, of them DXR's flag "
                "calls %.1f%% front faces, their winding normal (on the %zu the soup holds) faces the camera on "
                "%.1f%%; %zu on mirrored ones, %.1f%% (%zu, %.1f%%); of characters and props: %zu pixels not "
                "mirrored, %.1f%% fronts; %zu mirrored, %.1f%%\n",
                hits[0], share(fronts[0], hits[0]), wound[0], share(winding[0], wound[0]), hits[1],
                share(fronts[1], hits[1]), wound[1], share(winding[1], wound[1]), moving_hits[0],
                share(moving_fronts[0], moving_hits[0]), moving_hits[1], share(moving_fronts[1], moving_hits[1]));
    const size_t all = hits[0] + hits[1], front = fronts[0] + fronts[1];
    check(all >= 100000 && front >= all * 9 / 10,  // Kalm's scene holds part of the town: a quarter of the view
          "DXR's front-face flag does not call the faces the camera sees fronts (the probes' inside test)");
  }

  // The probes, every probe updatable in a frame (the convergence's), 128 rays an update.
  if (!ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
    std::printf("the probes: %s\n", error.c_str());
    return 2;
  }
  std::printf("the lamps' ring: %s\n",
              ff7rt::probes::LampsWhere() == ff7rt::probes::LampsMemory::kGpuUploadHeap ? "in video memory"
              : ff7rt::probes::LampsWhere() == ff7rt::probes::LampsMemory::kCopied    ? "copied into video memory"
                                                                                       : "in system memory");
  // --day-lamps: the nearest lamps::kMaxLamps (by distance less their radius, as lamps::Keeper keeps them) given to
  // the probes and the references for the day's runs; again after the probes are made again (their upload ring).
  std::vector<ff7rt::lamps::Lamp> day_lamps;
  if (!day_lamps_dir.empty()) {
    day_lamps = load_lamps(day_lamps_dir);
    const auto nearness = [&](const ff7rt::lamps::Lamp& l) {
      double d = 0;
      for (int a = 0; a < 3; ++a) d += (l.position[a] - camera[a]) * (l.position[a] - camera[a]);
      return std::sqrt(d) - 1 / l.inv_radius;
    };
    std::stable_sort(day_lamps.begin(), day_lamps.end(),
                     [&](const auto& a, const auto& b) { return nearness(a) < nearness(b); });
    const size_t all = day_lamps.size();
    if (day_lamps.size() > ff7rt::lamps::kMaxLamps) day_lamps.resize(ff7rt::lamps::kMaxLamps);
    std::printf("the day's lamps: the nearest %zu of %zu from %s\n", day_lamps.size(), all, day_lamps_dir.c_str());
    const size_t live = day_lamps.size();
    for (uint32_t copy = 1; copy <= gone_lamps; ++copy)
      for (size_t i = 0; i < live && day_lamps.size() < ff7rt::lamps::kMaxGiven; ++i) {
        ff7rt::lamps::Lamp gone = day_lamps[i];
        for (float& c : gone.color) c = gone_live ? 1e-20f : 0.0f;
        gone.marked = 1;
        gone.position[0] += 300.0f * copy;
        day_lamps.push_back(gone);
      }
    if (gone_lamps > 0)
      std::printf("  and %zu gone beside them (%s)\n", day_lamps.size() - live,
                  gone_live ? "a colour of 1e-20: live in the grid, as before build 45" : "no colour, marked");
  }
  const auto give_day_lamps = [&]() {
    if (day_lamps.empty()) return;
    lamp_count = static_cast<uint32_t>(day_lamps.size());
    lamp_address = ff7rt::probes::UploadLamps(day_lamps.data(), lamp_count);
    ref_lamp_address = lamp_address;
    ref_lamp_count = lamp_count;
  };
  give_day_lamps();
  ff7rt::probes::Settings every;  // every probe every frame: the convergence
  for (uint32_t& p : every.periods) p = 1;
  every.rays = rays;
  every.normal_lift = lift[0];
  every.view_lift = lift[1];
  every.sample_mode = sample_mode;
  every.hysteresis = hysteresis;
  every.adaptive_hysteresis = adaptive;
  every.too_near = build8.too_near;
  every.behind_margin = build8.behind_margin;
  ff7rt::probes::Settings game_schedule = every;  // the add-on's
  for (uint32_t c = 0; c < ff7rt::probes::kCascades; ++c) game_schedule.periods[c] = ff7rt::probes::Settings{}.periods[c];
  std::printf("the probes: %u rays an update, a point lifted %.3f spacings along its normal and %.3f toward the camera; "
              "the pixels' sampling %s; off within %.1f cm of a front face; behind past %.3f spacings\n",
              rays, lift[0], lift[1], sample_mode == 0 ? "the default" : "DDGI's every probe (--sample-mode 1)",
              every.too_near, every.behind_margin);
  uint32_t frame = 0;
  const auto update = [&](const ff7rt::probes::Settings& s, uint32_t frames_count, const float* at) {
    for (uint32_t f = 0; f < frames_count; f += 8)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::probes::RecordBegin(list);
        for (uint32_t g = f; g < std::min(f + 8, frames_count); ++g)
          ff7rt::probes::RecordUpdate(list, in, at, frame++, s, lamp_address, lamp_count);
        ff7rt::probes::RecordEnd(list);
      });
  };
  ID3D12Resource* out = gpu.Uav(pixels * 16);
  ID3D12Resource* zeros = gpu.Upload(std::vector<uint8_t>(pixels * 16, 0));
  // The test's end, wherever it ends: what every part shares released, the debug layer's errors and the verdict.
  const auto finish = [&]() {
    for (IUnknown* r : {static_cast<IUnknown*>(out), static_cast<IUnknown*>(zeros),
                        static_cast<IUnknown*>(paths_pso), static_cast<IUnknown*>(paths_long_pso),
                        static_cast<IUnknown*>(paths_one_pso), static_cast<IUnknown*>(facing_pso),
                        static_cast<IUnknown*>(our_depth_pso), static_cast<IUnknown*>(above_pso),
                        static_cast<IUnknown*>(test_root)})
      r->Release();
    ff7rt::probes::Shutdown();
    ff7rt::gi::Shutdown();
    ff7rt::scene_fit::Shutdown();
    scene.kalm.manager.Shutdown();
    const UINT64 errors = gpu.DebugErrors();
    std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
                gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
    return check.wrong == 0 && errors == 0 ? 0 : 1;
  };
  // The probes' light at every pixel (Out cleared first): E / pi, .w 1 where a cascade holds the point.
  const auto sample_light = [&]() {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(out, 0, zeros, 0, pixels * 16);
      ff7rt::compute::Transition(list, out, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      ff7rt::probes::RecordBegin(list);
      list->SetDescriptorHeaps(1, &scene.heap);
      ff7rt::probes::RecordSample(list, in, out->GetGPUVirtualAddress());
      ff7rt::probes::RecordEnd(list);
    });
    return gpu.ReadArray<float>(out, pixels * 4);
  };
  // The probes' share of back faces and how many are on (the state buffer), for the log.
  const auto probe_census = [&](const char* what) {
    const std::vector<uint32_t> state = gpu.ReadArray<uint32_t>(ff7rt::probes::StateBuffer(), ff7rt::probes::kProbes * 8);
    uint32_t lit[ff7rt::probes::kCascades] = {}, active[ff7rt::probes::kCascades] = {};
    double moved[ff7rt::probes::kCascades] = {};
    for (uint32_t p = 0; p < ff7rt::probes::kProbes; ++p) {
      const uint32_t c = p / ff7rt::probes::kProbesPerCascade, flags = state[p * 8 + 3];
      lit[c] += (flags & 2) != 0;
      active[c] += (flags & 3) == 3;
      float offset[3];
      memcpy(offset, &state[p * 8], 12);
      moved[c] += std::sqrt(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) > 0.01f;
    }
    std::printf("%s: probes lit %u %u %u, on (not in geometry) %u %u %u, moved off a surface %.0f %.0f %.0f (of %u a "
                "cascade)\n",
                what, lit[0], lit[1], lit[2], active[0], active[1], active[2], moved[0], moved[1], moved[2],
                ff7rt::probes::kProbesPerCascade);
  };

  // 3's half first: one bounce, converged (by day: not in the lamps' checks, nor what needs it below).
  const bool lamp_checks = !lamps_dir.empty();
  const bool diag_only = !sword_test.empty() || !emissive_test.empty() || rr_profile || !rr_frames.empty() || rr_only;
  ff7rt::probes::Settings one = every;
  one.one_bounce = true;
  std::vector<float> one_light, light;
  if (!lamp_checks) {
    if (light_only.empty() && !diag_only) {
      update(one, 256, camera);
      probe_census("one bounce, converged");
      one_light = sample_light();
      // Every bounce, converged: fresh probes (the buffers made again).
      ff7rt::probes::Shutdown();
      if (!ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
        std::printf("the probes: %s\n", error.c_str());
        return 2;
      }
      give_day_lamps();
    }
    update(every, 256, camera);
    probe_census("every bounce, converged");
    light = sample_light();
  }

  // --light-only: the converged probes' light (each pixel's E / pi and .w, float4) in the default sampling, DDGI's and
  // the share behind (after an update each to switch the mode), the probes' buffers as the default's sampling read them
  // (state, distance, irradiance) and what placed them, for tools that take a pixel's light apart probe by probe; no
  // checks.
  if (!light_only.empty() && !lamp_checks) {
    const auto write = [&](const std::string& name, const void* data, size_t bytes) {
      std::ofstream f(light_only + name, std::ios::binary);
      f.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
      return f.good();
    };
    bool written = write("_light.bin", light.data(), light.size() * 4);
    const std::vector<uint32_t> state =
        gpu.ReadArray<uint32_t>(ff7rt::probes::StateBuffer(), size_t{ff7rt::probes::kProbes} * 8);
    const std::vector<uint32_t> distance = gpu.ReadArray<uint32_t>(
        ff7rt::probes::DistanceBuffer(), size_t{ff7rt::probes::kProbes} * ff7rt::probes::kDistanceBytes / 4);
    const std::vector<uint32_t> irradiance = gpu.ReadArray<uint32_t>(
        ff7rt::probes::IrradianceBuffer(), size_t{ff7rt::probes::kProbes} * ff7rt::probes::kIrradianceBytes / 4);
    written = written && write("_state.bin", state.data(), state.size() * 4) &&
              write("_distance.bin", distance.data(), distance.size() * 4) &&
              write("_irradiance.bin", irradiance.data(), irradiance.size() * 4);
    // The last update's fixed rays (every probe updated in it, k = the probe's index): their signed distances, what
    // the state's classification and relocation decided from (probes.hlsl, Blend), kFixedRays floats a probe.
    {
      const uint32_t stride = rays + ff7rt::probes::kFixedRays;
      const std::vector<float> all_rays =
          gpu.ReadArray<float>(ff7rt::probes::RaysBuffer(), size_t{ff7rt::probes::kProbes} * stride * 4);
      std::vector<float> fixed(size_t{ff7rt::probes::kProbes} * ff7rt::probes::kFixedRays);
      for (size_t k = 0; k < ff7rt::probes::kProbes; ++k)
        for (uint32_t f = 0; f < ff7rt::probes::kFixedRays; ++f)
          fixed[k * ff7rt::probes::kFixedRays + f] = all_rays[(k * stride + rays + f) * 4 + 3];
      written = written && write("_fixed_rays.bin", fixed.data(), fixed.size() * 4);
    }
    ff7rt::probes::Settings modes = game_schedule;
    modes.sample_mode = 1;
    update(modes, 1, camera);
    const std::vector<float> ddgi = sample_light();
    modes.sample_mode = 2;
    update(modes, 1, camera);
    const std::vector<float> behind = sample_light();
    written = written && write("_ddgi.bin", ddgi.data(), ddgi.size() * 4) &&
              write("_behind.bin", behind.data(), behind.size() * 4);
    for (const AboveGrid& g : above) {
      const size_t points = size_t{g.columns} * g.rows;
      if (const HRESULT removed = gpu.device->GetDeviceRemovedReason(); FAILED(removed)) {
        std::printf("--above %s: the device was removed before it (0x%08lx)\n", g.name.c_str(),
                    static_cast<unsigned long>(removed));
        written = false;
        break;
      }
      // Rows padded to the thread groups' 8: Above checks the columns, not the rows, and writes through a root UAV (no
      // bounds): a grid of 700 rows wrote 4 rows past a buffer of 700 and the device was removed.
      ID3D12Resource* grid = gpu.Uav(size_t{g.columns} * ((g.rows + 7) / 8 * 8) * 16);
      if (grid == nullptr) {
        std::printf("--above %s: no buffer for it\n", g.name.c_str());
        written = false;
        break;
      }
      uint32_t step_bits;
      memcpy(&step_bits, &g.step, 4);
      const float corner[3] = {g.x0, g.y0, g.z};
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        bind_test(list, above_pso, grid, in, step_bits, g.columns, g.up, corner);
        list->Dispatch((g.columns + 7) / 8, (g.rows + 7) / 8, 1);
      });
      const std::vector<float> values = gpu.ReadArray<float>(grid, points * 4);
      grid->Release();
      if (const HRESULT removed = gpu.device->GetDeviceRemovedReason(); FAILED(removed))
        std::printf("--above %s: the device was removed by it (0x%08lx): its values are not to be trusted\n",
                    g.name.c_str(), static_cast<unsigned long>(removed));
      written = written && write("_above_" + g.name + ".bin", values.data(), values.size() * 4);
      std::printf("--above %s: %u x %u points from %.1f %.1f %.1f cm, %.2f cm apart, %s%s\n", g.name.c_str(),
                  g.columns, g.rows, g.x0, g.y0, g.z, g.step, (g.up & 1) != 0 ? "up" : "down",
                  (g.up & 2) != 0 ? ", normals" : "");
    }
    int origins[ff7rt::probes::kCascades][3];
    ff7rt::probes::Place(camera, origins);
    std::ofstream info(light_only + "_info.txt");
    info << "width " << width << "\nheight " << height << "\npre_exposure " << scene.pre_exposure << "\ncamera "
         << camera[0] << " " << camera[1] << " " << camera[2] << "\npre " << pre[0] << " " << pre[1] << " " << pre[2]
         << "\nlift " << lift[0] << " " << lift[1] << "\ntoo_near " << every.too_near << "\nbehind_margin "
         << every.behind_margin << "\nview " << argv[3] << "\ndepth " << argv[2] << "\ngbuffer_a " << argv[5]
         << "\ngbuffer_b " << argv[6] << "\n";
    for (uint32_t c = 0; c < ff7rt::probes::kCascades; ++c)
      info << "cascade " << c << " origin " << origins[c][0] << " " << origins[c][1] << " " << origins[c][2]
           << " spacing " << ff7rt::probes::kSpacing[c] << " z_shift " << ff7rt::probes::kZShift[c] << "\n";
    written = written && info.good();
    std::printf("--light-only: the converged light (the default, DDGI's, the share behind) and the probes' buffers %s "
                "%s_*\n",
                written ? "written to" : "NOT written to", light_only.c_str());
    check(written, "--light-only's files not written");
    return finish();
  }

  // Build 2's check 1, still state: 64 frames of the add-on's schedule with the view still; after each, the probes whose
  // on/off or position changed since the frame before (session 38: a probe at the market switched itself off and on,
  // and the light it gives the pixels round it pulsed).
  if (!lamp_checks && !diag_only) {
    const auto read_state = [&]() {
      return gpu.ReadArray<uint32_t>(ff7rt::probes::StateBuffer(), ff7rt::probes::kProbes * 8);
    };
    std::vector<uint32_t> last = read_state();
    std::vector<uint8_t> switched(ff7rt::probes::kProbes, 0), moved(ff7rt::probes::kProbes, 0);
    uint32_t switches = 0, moves = 0;
    for (uint32_t f = 0; f < 64; ++f) {
      update(game_schedule, 1, camera);
      const std::vector<uint32_t> now = read_state();
      for (uint32_t p = 0; p < ff7rt::probes::kProbes; ++p) {
        if ((now[p * 8 + 3] & 1) != (last[p * 8 + 3] & 1)) {
          ++switches;
          switched[p] = 1;
        }
        if (memcmp(&now[p * 8], &last[p * 8], 12) != 0) {
          ++moves;
          moved[p] = 1;
        }
      }
      last = now;
    }
    const auto count = [](const std::vector<uint8_t>& v) {
      return static_cast<uint32_t>(std::count(v.begin(), v.end(), uint8_t{1}));
    };
    std::printf("still state: over 64 frames of the add-on's schedule with the view still, %u switches on or off by %u "
                "probes, %u moves by %u probes\n",
                switches, count(switched), moves, count(moved));
    check(switches == 0 && moves == 0, "probes switch themselves on or off, or move, with the view still");
  }

  std::vector<float> our_depth;  // the depth our scene gives (OurDepth), kept for --images
  // Build 2's check 2, the verdict on our scene's fit (src/scene_fit.cpp): the depth our scene gives
  // (tests/gi_reference.hlsl, OurDepth) fits, judgement after judgement (the game's own depth of Kalm does not fit the
  // tests' scene, which holds only part of the town: reported); a wall 3 m in front of the camera (our surfaces farther
  // than it) and one 90 m away (ours nearer) do not, from their first judgement; with that verdict 8 frames of the
  // probes change none of them and light no pixel; our depth fits again after. Its cost: the mean of 16 judgements
  // (timestamps). (The sun's and the AO's passes leaving the game's textures alone under that verdict:
  // tests/sun_shadow_test.cpp and tests/ao_test.cpp.)
  {
    // A plane at a distance in front of the camera: the device depth (reverse Z) whose point at the view's centre lies
    // that far from it, through the View's ClipToTranslatedWorld (scene_rays.hlsli's Unproject), by bisection.
    float clip[4][4] = {};
    if (view.size() >= FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD + sizeof(clip))
      memcpy(clip, view.data() + FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD, sizeof(clip));
    const auto centre_distance = [&](double z) {
      double h[4], d = 0;
      for (int i = 0; i < 4; ++i) h[i] = z * clip[2][i] + clip[3][i];
      for (int a = 0; a < 3; ++a) d += (h[a] / h[3] - translated_camera[a]) * (h[a] / h[3] - translated_camera[a]);
      return std::sqrt(d);
    };
    const auto device_z_at = [&](double distance) {
      double near_z = 1, far_z = 1e-9;  // reverse Z: 1 the near plane
      for (int i = 0; i < 100; ++i) {
        const double mid = 0.5 * (near_z + far_z);
        (centre_distance(mid) > distance ? far_z : near_z) = mid;
      }
      return static_cast<float>(0.5 * (near_z + far_z));
    };
    // The depths judged: our scene's own (slot 0), walls 3 m and 90 m in front of the camera (slots 1 and 2).
    std::vector<float> depths[3];
    {
      ID3D12Resource* traced = gpu.Uav(pixels * 16);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        bind_test(list, our_depth_pso, traced, in, 0, 0, 0);
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
      });
      const std::vector<float> values = gpu.ReadArray<float>(traced, pixels * 4);
      traced->Release();
      depths[0].resize(pixels);
      for (size_t p = 0; p < pixels; ++p) depths[0][p] = values[p * 4];
      our_depth = depths[0];
    }
    const double wall_cm[2] = {300, 9000};
    for (int i = 0; i < 2; ++i) depths[1 + i].assign(pixels, device_z_at(wall_cm[i]));
    ID3D12Resource* walls[3] = {};
    for (int i = 0; i < 3; ++i) {
      std::vector<uint8_t> bytes(pixels * 4);
      memcpy(bytes.data(), depths[i].data(), bytes.size());
      walls[i] = ff7rt::test::PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R32_FLOAT);
    }
    ID3D12DescriptorHeap* wall_heap = nullptr;
    const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&wall_heap));
    const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (int i = 0; i < 3; ++i) {
      D3D12_CPU_DESCRIPTOR_HANDLE h = wall_heap->GetCPUDescriptorHandleForHeapStart();
      h.ptr += SIZE_T{static_cast<UINT>(i)} * increment;
      gpu.device->CreateShaderResourceView(walls[i], nullptr, h);
    }
    const auto wall_slot = [&](int i) {
      D3D12_GPU_DESCRIPTOR_HANDLE h = wall_heap->GetGPUDescriptorHandleForHeapStart();
      h.ptr += UINT64{static_cast<UINT>(i)} * increment;
      return h;
    };
    ff7rt::scene_fit::Inputs fit_in;
    fit_in.view = in.view;
    fit_in.tlas = in.tlas;
    fit_in.records = in.records;
    fit_in.uv_soup = in.uv_soup;
    fit_in.masks = in.masks;
    memcpy(fit_in.alpha_limits, in.alpha_limits, sizeof(fit_in.alpha_limits));
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(2 * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    double judge_ms = 0;
    const auto judge = [&](ID3D12DescriptorHeap* h, D3D12_GPU_DESCRIPTOR_HANDLE depth) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &h);
        ff7rt::scene_fit::Inputs f = fit_in;
        f.depth = depth;
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        ff7rt::scene_fit::Record(list, f);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
      });
      const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 2);
      judge_ms = static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(ticks);
      return gpu.ReadArray<uint32_t>(ff7rt::scene_fit::Buffer(), ff7rt::scene_fit::kWords);
    };
    uint32_t fitted = 0;
    double mean_ms = 0;
    std::vector<uint32_t> w;
    for (int f = 0; f < 16; ++f) {
      w = judge(wall_heap, wall_slot(0));
      fitted += w[0] == 0;
      mean_ms += judge_ms / 16;
    }
    std::printf("the scene's fit: the depth our scene gives judged to fit %u of 16 times; the last judgement's %u "
                "points nearer than 100 m: ours within 1%% %u, nearer %u, farther %u, no hit %u; a judgement %.4f ms\n",
                fitted, w[1], w[2], w[3], w[4], w[5], mean_ms);
    check(fitted == 16, "the depth our scene gives is not judged to fit it");
    const std::vector<uint32_t> game = judge(scene.heap, scene.Slot(0));
    const std::vector<uint32_t> back = judge(wall_heap, wall_slot(0));
    std::printf("  the game's own depth of Kalm against the tests' part of the town: %s (of %u points ours within 1%% "
                "%u, nearer %u, farther %u, no hit %u); our depth after it: %s\n",
                game[0] == 0 ? "fits" : "does not fit", game[1], game[2], game[3], game[4], game[5],
                back[0] == 0 ? "fits" : "does not fit");
    check(back[0] == 0, "the depth our scene gives is not judged to fit it again after a view that did not fit");
    const std::vector<uint32_t> near_wall = judge(wall_heap, wall_slot(1));
    // The probes under that verdict: their state and irradiance before and after 8 frames, and the light they give.
    const auto snapshot = [&]() {
      std::vector<uint32_t> s = gpu.ReadArray<uint32_t>(ff7rt::probes::StateBuffer(), ff7rt::probes::kProbes * 8);
      const std::vector<uint32_t> irradiance = gpu.ReadArray<uint32_t>(
          ff7rt::probes::IrradianceBuffer(), size_t{ff7rt::probes::kProbes} * ff7rt::probes::kIrradianceBytes / 4);
      s.insert(s.end(), irradiance.begin(), irradiance.end());
      return s;
    };
    const std::vector<uint32_t> probes_before = snapshot();
    const uint32_t frame_before = frame;  // the later checks' frames as without these (which probes update when)
    update(game_schedule, 8, camera);
    frame = frame_before;
    const bool probes_same = snapshot() == probes_before;
    const std::vector<float> unfit_light = sample_light();
    size_t lit = 0;
    for (size_t p = 0; p < pixels; ++p) lit += unfit_light[p * 4 + 3] > 0;
    const std::vector<uint32_t> far_wall = judge(wall_heap, wall_slot(2));
    w = judge(wall_heap, wall_slot(0));
    std::printf("  a wall 3 m in front: %s (of %u points ours within 1%% %u, nearer %u, farther %u, no hit %u); with "
                "it 8 frames of the probes changed them %s and lit %zu pixels; a wall 90 m away: %s (of %u, within %u, "
                "nearer %u, farther %u, no hit %u); our depth again: %s\n",
                near_wall[0] == 0 ? "fits" : "does not fit", near_wall[1], near_wall[2], near_wall[3], near_wall[4],
                near_wall[5], probes_same ? "not at all" : "SOME", lit, far_wall[0] == 0 ? "fits" : "does not fit",
                far_wall[1], far_wall[2], far_wall[3], far_wall[4], far_wall[5],
                w[0] == 0 ? "fits" : "does not fit");
    check(near_wall[0] != 0 && far_wall[0] != 0, "a wall's depth is judged to fit our scene");
    check(probes_same && lit == 0, "with our scene judged not to fit the view, the probes traced, blended or lit");
    check(w[0] == 0, "the depth our scene gives is not judged to fit it again after the walls");
    // The predicate each judgement leaves (scene_fit.hpp; docs/plan.md, "The game's passes ours replace, as the
    // default"): a copy of a 1 under kWhereNotFits (the game's pass) and one under kWhereFits (what stands in for it),
    // each into a word of its own, in a list after the judgement's (the AO chain's case: the frame before's judgement)
    // and in the judgement's own list after it (the sun's projections and the SSR). Each time exactly the one meant
    // runs: after our depth the second, after the 3 m wall the first.
    {
      const uint32_t ones[2] = {1, 1};
      ID3D12Resource* source = gpu.Upload(ones, sizeof(ones));
      const auto copies = [&](ID3D12GraphicsCommandList* list, ID3D12Resource* into) {
        ff7rt::scene_fit::BeginPredicate(list, ff7rt::scene_fit::Run::kWhereNotFits);
        list->CopyBufferRegion(into, 0, source, 0, 4);
        ff7rt::scene_fit::Predicate(list, ff7rt::scene_fit::Run::kWhereFits);
        list->CopyBufferRegion(into, 4, source, 4, 4);
        ff7rt::scene_fit::EndPredicate(list);
      };
      // depth: a slot of wall_heap to judge first in the same list, or -1 for none (a list of its own after the last).
      const auto predicated = [&](int depth) {
        const uint32_t zeros[2] = {0, 0};
        ID3D12Resource* into = gpu.Default(zeros, sizeof(zeros));
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          if (depth >= 0) {
            list->SetDescriptorHeaps(1, &wall_heap);
            ff7rt::scene_fit::Inputs f = fit_in;
            f.depth = wall_slot(depth);
            ff7rt::scene_fit::Record(list, f);
          }
          copies(list, into);
        });
        const std::vector<uint32_t> ran = gpu.ReadArray<uint32_t>(into, 2);
        into->Release();
        return ran;
      };
      const std::vector<uint32_t> after_ours = predicated(-1);  // the last judgement: our depth again
      (void)judge(wall_heap, wall_slot(1));
      const std::vector<uint32_t> after_wall = predicated(-1);
      const std::vector<uint32_t> ours_in_list = predicated(0);
      const std::vector<uint32_t> wall_in_list = predicated(1);
      const std::vector<uint32_t> ours_again = predicated(0);
      const auto said = [](const std::vector<uint32_t>& r) {
        return std::string(r[0] != 0 ? "the game's pass ran" : "the game's pass did not run") +
               (r[1] != 0 ? ", what stands in for it ran" : ", what stands in for it did not");
      };
      std::printf("  the predicate: after our depth (a list of its own) %s; after the 3 m wall %s; in the judgement's "
                  "own list, our depth %s, the wall %s, our depth again %s\n",
                  said(after_ours).c_str(), said(after_wall).c_str(), said(ours_in_list).c_str(),
                  said(wall_in_list).c_str(), said(ours_again).c_str());
      const auto fits_said = [](const std::vector<uint32_t>& r) { return r[0] == 0 && r[1] == 1; };
      const auto unfit_said = [](const std::vector<uint32_t>& r) { return r[0] == 1 && r[1] == 0; };
      check(fits_said(after_ours) && fits_said(ours_in_list) && fits_said(ours_again),
            "with our scene judged to fit, the predicate ran the game's pass or not what stands in for it");
      check(unfit_said(after_wall) && unfit_said(wall_in_list),
            "with our scene judged not to fit, the predicate ran what stands in for the game's pass or not the game's");
      source->Release();
    }
    for (IUnknown* r : {static_cast<IUnknown*>(walls[0]), static_cast<IUnknown*>(walls[1]),
                        static_cast<IUnknown*>(walls[2]), static_cast<IUnknown*>(wall_heap),
                        static_cast<IUnknown*>(queries), static_cast<IUnknown*>(stamps)})
      ff7rt::compute::Release(r);
  }

  // The pixels whose surface the tests' scene holds: the depth our scene gives within 1% of the game's distance (reverse
  // Z: the distance goes as 1 / z), the game's depth read as tests/textures.hpp's DepthTexture reads it.
  std::vector<uint8_t> fits(pixels, 0);
  size_t fitting = 0, surfaces = 0;
  {
    const std::vector<uint8_t> raw =
        ff7rt::test::ReadFile(ff7rt::test::SceneDepthStem(argv[2]).string() + ".bin");
    for (size_t p = 0; p < pixels && raw.size() >= pixels * 8 && p < our_depth.size(); ++p) {
      float game_z = 0;
      memcpy(&game_z, raw.data() + p * 8, 4);
      if (!(game_z > 0)) continue;
      ++surfaces;
      fits[p] = our_depth[p] > 0 && std::fabs(game_z / our_depth[p] - 1) <= 0.01f;
      fitting += fits[p];
    }
    std::printf("the pixels whose surface the tests' scene holds (ours within 1%% of the game's depth): %zu of %zu "
                "(%.1f%%)\n",
                fitting, surfaces, surfaces > 0 ? 100.0 * static_cast<double>(fitting) / static_cast<double>(surfaces) : 0.0);
    check(fitting >= pixels / 10, "too few pixels whose surface the tests' scene holds to report on them");
  }

  // G-buffer C, the texture the composite's dump binds as GBufferCTexture (its state.txt: Kalm's tex2317, the market's
  // tex2304; the market's first runs read Kalm's name, found none, and the composite's measure came out the probes' own
  // light): build 5's check 2 and the specular reference read it. And the game's SSR as the composite read it
  // (ScreenSpaceReflectionsTexture, R16G16B16A16: stage 6's game form starts from it).
  const std::filesystem::path composite_dump = std::filesystem::path(argv[7]).parent_path();
  const std::vector<uint8_t> gbuffer_c =
      ff7rt::test::ReadFile(ff7rt::test::DumpTexture(composite_dump, "GBufferCTexture"));
  const std::vector<uint8_t> ssr_capture =
      ff7rt::test::ReadFile(ff7rt::test::DumpTexture(composite_dump, "ScreenSpaceReflectionsTexture"));

  // The reference of every bounce at every fourth pixel each way: 32 dispatches of 32 paths, to the brief's 6 hits; and
  // to 16 (the light past the sixth bounce, reported).
  const uint32_t ref_w = (width + kStep / 2 - 1) / kStep, ref_h = (height + kStep / 2 - 1) / kStep;
  const auto run_reference = [&](ID3D12PipelineState* state) {
    ID3D12Resource* sum = gpu.Uav(size_t{ref_w} * ref_h * 16);
    for (uint32_t d = 0; d < kRefDispatches; d += 4)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        for (uint32_t e = d; e < d + 4; ++e) {
          ff7rt::gi::LightInputs li = in;
          li.rays = kRefSamples;
          li.frame = e;
          bind_test(list, state, sum, li, kStep, ref_w, 0x9A7Bu);
          list->Dispatch((ref_w + 7) / 8, (ref_h + 7) / 8, 1);
          ff7rt::compute::UavBarrier(list);
        }
      });
    std::vector<float> values = gpu.ReadArray<float>(sum, size_t{ref_w} * ref_h * 4);
    sum->Release();
    return values;
  };
  // Stage 6's reference (--specular-reference <prefix>; docs/plan.md, stage 6, "The path tracer's first piece"): the
  // furnace (its check 2), then the specular light at the reference's pixels twice, 1,024 paths a pixel each run with
  // its own seed (check 3), its multiple-scattering compensation's E from the furnace's quadratures; written for the
  // comparison with the game's (tools/specular_compare.py):
  // <prefix>_specular.bin, float32 x 8 a reference pixel in rows of ref_w (the first run's light, pre-exposed rgb; the
  // roughness the composite shades with; the second run's; 1 where the tests' scene holds the pixel), and with
  // --images the mean as a picture. Then the test ends: the rest of its checks are not run.
  if (!specular_reference.empty()) {
    ID3D12PipelineState* furnace_pso = pso(kGiFurnace, sizeof(kGiFurnace), "the GGX sampling's furnace");
    ID3D12PipelineState* specular_pso = pso(kGiSpecular, sizeof(kGiSpecular), "the specular reference");
    if (furnace_pso == nullptr || specular_pso == nullptr) {
      std::printf("%s\n", error.c_str());
      return 2;
    }
    // Check 2 and E's table: 64 x 64 cells of roughness by N.V, the sampling's mean of 16 x 65,535 samples a cell, the
    // quadrature and the game's fit (gi_reference.hlsl, Furnace). The sampling judged against the quadrature on the
    // brief's range (roughness 0.05-1, N.V 0.1-1); the game's fit reported against it (the brief first judged the
    // sampling against the fit, which proved up to 6% high at grazing angles: 2026-11-23, docs/plan.md).
    constexpr uint32_t kCells = 64;
    ID3D12Resource* e_table = gpu.Uav(kCells * kCells * 16);
    {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        ff7rt::gi::LightInputs li = in;
        li.rays = 0xFFFF;
        li.frame = 0;
        bind_test(list, furnace_pso, e_table, li, kCells, 0, 0x51F7u);
        list->Dispatch((kCells + 7) / 8, (kCells + 7) / 8, 1);
      });
      const std::vector<float> f = gpu.ReadArray<float>(e_table, kCells * kCells * 4);
      std::vector<double> sampling_off, fit_off;
      double worst = 0, worst_signed = 0, worst_roughness = 0, worst_nov = 0, fit_worst = 0, fit_signed = 0;
      double fit_roughness = 0, fit_nov = 0;
      for (uint32_t j = 0; j < kCells; ++j)
        for (uint32_t i = 0; i < kCells; ++i) {
          const float* c = f.data() + (size_t{j} * kCells + i) * 4;
          const double roughness = static_cast<double>(i) / (kCells - 1), nov = 0.02 + 0.98 * j / (kCells - 1);
          if (roughness < 0.05 || nov < 0.1) continue;
          const double d = c[0] / std::max(1e-9f, c[1]) - 1, e = c[2] / std::max(1e-9f, c[1]) - 1;
          sampling_off.push_back(std::fabs(d));
          fit_off.push_back(std::fabs(e));
          if (std::fabs(d) > worst) {
            worst = std::fabs(d);
            worst_signed = d;
            worst_roughness = roughness;
            worst_nov = nov;
          }
          if (std::fabs(e) > fit_worst) {
            fit_worst = std::fabs(e);
            fit_signed = e;
            fit_roughness = roughness;
            fit_nov = nov;
          }
        }
      std::printf("the furnace (stage 6's reference, check 2): GGX's directional albedo with Fresnel 1 on %zu cells of "
                  "roughness 0.05-1 by N.V 0.1-1: the sampling's mean weight over the quadrature minus 1, at the median "
                  "|%.4f|, the 90th percentile |%.4f|, the worst %+.4f (roughness %.2f, N.V %.2f); the game's fit over "
                  "the quadrature minus 1 (reported) |%.4f|, |%.4f|, the worst %+.4f (roughness %.2f, N.V %.2f)\n",
                  sampling_off.size(), Percentile(sampling_off, 0.5), Percentile(sampling_off, 0.9), worst_signed,
                  worst_roughness, worst_nov, Percentile(fit_off, 0.5), Percentile(fit_off, 0.9), fit_signed,
                  fit_roughness, fit_nov);
      check(worst <= 0.01, "the GGX sampling's mean weight is more than 1% off the quadrature (the furnace)");
    }
    e_table_address = e_table->GetGPUVirtualAddress();
    // The reference, twice (check 3).
    check(gbuffer_c.size() >= pixels * 4, "no G-buffer C in the composite's dump: the specular reference");
    ID3D12Resource* c_buffer = gbuffer_c.size() >= pixels * 4 ? gpu.Default(gbuffer_c.data(), pixels * 4) : nullptr;
    gbuffer_c_address = c_buffer != nullptr ? c_buffer->GetGPUVirtualAddress() : 0;
    const auto specular_run = [&](uint32_t seed) {
      ID3D12Resource* sum = gpu.Uav(size_t{ref_w} * ref_h * 16);
      for (uint32_t d = 0; d < kRefDispatches; d += 4)
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          for (uint32_t e = d; e < d + 4; ++e) {
            ff7rt::gi::LightInputs li = in;
            li.rays = kRefSamples;
            li.frame = e;
            bind_test(list, specular_pso, sum, li, kStep, ref_w, seed);
            list->Dispatch((ref_w + 7) / 8, (ref_h + 7) / 8, 1);
            ff7rt::compute::UavBarrier(list);
          }
        });
      std::vector<float> values = gpu.ReadArray<float>(sum, size_t{ref_w} * ref_h * 4);
      sum->Release();
      return values;
    };
    const std::vector<float> first = specular_run(0x5EC1u), second = specular_run(0x5EC2u);
    gbuffer_c_address = 0;
    e_table_address = 0;
    if (c_buffer != nullptr) c_buffer->Release();
    e_table->Release();
    // The roughness the composite shades with (path_trace.hlsli's GameRoughness), from G-buffer B's bytes.
    const std::vector<uint8_t> gbuffer_b = ff7rt::test::ReadFile(argv[6]);
    std::vector<float> written(size_t{ref_w} * ref_h * 8, 0.0f), mean_rgb(size_t{ref_w} * ref_h * 3, 0.0f);
    std::vector<double> tile_first, tile_second;
    constexpr uint32_t kTileRef = 64 / kStep;  // reference pixels a 64 px tile's side
    const uint32_t tiles_x = (ref_w + kTileRef - 1) / kTileRef, tiles_y = (ref_h + kTileRef - 1) / kTileRef;
    tile_first.assign(size_t{tiles_x} * tiles_y, 0.0);
    tile_second.assign(tile_first.size(), 0.0);
    for (uint32_t j = 0; j < ref_h; ++j)
      for (uint32_t i = 0; i < ref_w; ++i) {
        const size_t r = size_t{j} * ref_w + i;
        const uint32_t x = i * kStep + kStep / 2, y = j * kStep + kStep / 2;
        const size_t p = size_t{y} * width + x;
        float* o = written.data() + r * 8;
        if (p * 4 + 3 < gbuffer_b.size()) {
          const uint32_t model = gbuffer_b[p * 4 + 3] & 15u;
          const float blue = gbuffer_b[p * 4] / 255.0f;
          o[3] = model == 3 ? blue * 0.93655f : model == 7 ? 0.48f : blue;
        }
        o[7] = fits[p] ? 1.0f : 0.0f;
        if (first[r * 4 + 3] <= 0 || second[r * 4 + 3] <= 0) continue;
        for (int c = 0; c < 3; ++c) {
          o[c] = in.pre_exposure * first[r * 4 + c] / first[r * 4 + 3];
          o[4 + c] = in.pre_exposure * second[r * 4 + c] / second[r * 4 + 3];
          mean_rgb[r * 3 + c] = (o[c] + o[4 + c]) / 2;
        }
        if (!fits[p]) continue;
        const size_t t = size_t{j / kTileRef} * tiles_x + i / kTileRef;
        tile_first[t] += Luminance(o[0], o[1], o[2]);
        tile_second[t] += Luminance(o[4], o[5], o[6]);
      }
    std::vector<double> ratios;
    double brightest = 0;
    for (double v : tile_second) brightest = std::max(brightest, v);
    for (size_t t = 0; t < tile_first.size(); ++t)
      if (tile_second[t] > brightest * 1e-3) ratios.push_back(tile_first[t] / tile_second[t] - 1);
    const double p10 = Percentile(ratios, 0.1), p50 = Percentile(ratios, 0.5), p90 = Percentile(ratios, 0.9);
    std::printf("the specular reference (stage 6, check 3): two runs of %u paths a pixel, the first over the second "
                "minus 1 in %zu tiles of 64 x 64 with light at the 10th, 50th, 90th percentiles %+.4f %+.4f %+.4f\n",
                kRefDispatches * kRefSamples, ratios.size(), p10, p50, p90);
    check(std::fabs(p50) <= 0.02 && std::fabs(p10) <= 0.05 && std::fabs(p90) <= 0.05,
          "the specular reference's two runs differ (not converged)");
    {
      std::ofstream f(specular_reference + "_specular.bin", std::ios::binary);
      f.write(reinterpret_cast<const char*>(written.data()), static_cast<std::streamsize>(written.size() * 4));
      check(static_cast<bool>(f), "the specular reference's file not written");
      std::printf("  written to %s_specular.bin (%u x %u reference pixels, 8 floats each)\n",
                  specular_reference.c_str(), ref_w, ref_h);
    }
    if (!images.empty()) WritePfm(images + "_specular.pfm", ref_w, ref_h, mean_rgb);
    furnace_pso->Release();
    specular_pso->Release();
    return finish();
  }

  // The screen probes' brief, step 1 (--gather): the light gathered at the reference's pixels, the probes as they stand
  // for every later bounce (probes.hlsl, Gather), kRefDispatches dispatches of kRefSamples rays, the same rays at every
  // call (their seeds the dispatch's); placed at their pixels in a view-sized array (.w the rays) for tiles_of. The
  // pipeline made anew on the probes' root signature each time (the lamps' checks make the probes afresh).
  const auto gather_raw = [&]() {
    std::vector<float> values;
    ID3D12PipelineState* pso =
        gather_hits == 2
            ? ff7rt::compute::MakePipeline(gpu.device, ff7rt::probes::RootSignature(), kProbeGather2,
                                           sizeof(kProbeGather2), "the light gathered at the pixels, two hits traced",
                                           &error)
            : ff7rt::compute::MakePipeline(gpu.device, ff7rt::probes::RootSignature(), kProbeGather,
                                           sizeof(kProbeGather), "the light gathered at the pixels", &error);
    if (pso == nullptr) {
      std::printf("the gather: %s\n", error.c_str());
      return values;
    }
    ID3D12Resource* sum = gpu.Uav(size_t{ref_w} * ref_h * 16);
    for (uint32_t d = 0; d < kRefDispatches; d += 4)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        ff7rt::probes::RecordBegin(list);
        list->SetDescriptorHeaps(1, &scene.heap);
        for (uint32_t e = d; e < d + 4; ++e) {
          ff7rt::gi::LightInputs li = in;
          li.rays = kRefSamples;
          li.frame = e;
          li.out_pitch = ref_w;
          ff7rt::probes::RecordGather(list, li, pso, sum->GetGPUVirtualAddress(), kStep);
          ff7rt::compute::UavBarrier(list);
        }
        ff7rt::probes::RecordEnd(list);
      });
    values = gpu.ReadArray<float>(sum, size_t{ref_w} * ref_h * 4);
    sum->Release();
    pso->Release();
    return values;
  };
  const auto place_gathered = [&](const std::vector<float>& values) {
    std::vector<float> placed(pixels * 4, 0.0f);
    if (values.size() < size_t{ref_w} * ref_h * 4) return placed;
    for (uint32_t j = 0; j < ref_h; ++j)
      for (uint32_t i = 0; i < ref_w; ++i) {
        const size_t p = size_t{j * kStep + kStep / 2} * width + i * kStep + kStep / 2;
        for (int c = 0; c < 4; ++c) placed[p * 4 + c] = values[(size_t{j} * ref_w + i) * 4 + c];
      }
    return placed;
  };
  const auto gather_light = [&]() { return place_gathered(gather_raw()); };
  // The screen probes' build, stage A (--screen-probes N; docs/plan.md, stage 5, "Screen probes, the build"): N frames of
  // the screen probes on the probes as they stand (each frame its own placing and rays), their light at every pixel
  // summed (.w the frames), made afresh on the probes' root signature each time.
  ID3D12Resource* screen_out = gpu.Uav(pixels * 16);
  std::vector<float> screen_fallbacks;  // the last screen_light's: per pixel the frames the cascades took it in
  const auto screen_settings = [&]() {
    ff7rt::screen_probes::Settings s;
    s.hits = static_cast<uint32_t>(gather_hits);
    if (screen_plane > 0) s.plane_share = screen_plane;
    s.filter = screen_filter;
    s.adaptive = screen_adaptive;
    s.fixed_placing = screen_fixed_placing;
    s.fixed_rays = screen_fixed_rays;
    s.rays = screen_rays;
    s.outlier_cap = screen_cap;
    s.filter_adaptive = screen_filter_adaptive;
    s.trace_skip = screen_trace_skip;
    s.hit_lookup = screen_hit_lookup;
    s.along_reflection = screen_along;
    return s;
  };
  // Stage B (check 3): the screen probes as the add-on would run them (the cascades updated a frame on the add-on's
  // schedule, then the screen probes with their temporal filter), `warmup` frames, then 32 frames each read back: each
  // pixel's light's deviation over its mean; then 32 samples 8 frames apart (the drift's measure). On the pixels the
  // tests' scene holds, of the tiles `lit` marks (all: empty). Its medians and 90th percentiles: noise then drift.
  // The noise also against the pixel's 64 px tile's light (what the eye adapts to there; 2026-11-23, the market's
  // night: its noisiest tenth were pixels a thousandth of their tile's light, black in the reference too): each pixel's
  // deviation over the larger of its own light and a tenth of its tile's (the floored measure), and over its tile's.
  // ScreenSteadiness is defined in probes_test.hpp.
  const auto screen_steadiness = [&](uint32_t warmup, const std::vector<uint8_t>& lit, const std::string& dump_name) {
    ScreenSteadiness result;
    if (!ff7rt::screen_probes::Initialize(gpu.device, width, height, &error)) {
      std::printf("the screen probes: %s\n", error.c_str());
      return result;
    }
    const ff7rt::screen_probes::Settings settings = screen_settings();
    constexpr uint32_t kTile = 64, kSamples = 32;
    const uint32_t tiles_x = (width + kTile - 1) / kTile;
    uint32_t g = 0;
    const auto frame_light = [&](bool read) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
        ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::probes::RecordBegin(list);
        ff7rt::probes::RecordUpdate(list, in, camera, frame++, game_schedule, lamp_address, lamp_count);
        ff7rt::gi::LightInputs li = in;
        li.frame = 9000 + screen_frame_base + g++;
        ff7rt::screen_probes::Record(list, li, settings, screen_out->GetGPUVirtualAddress());
        ff7rt::probes::RecordEnd(list);
      });
      return read ? gpu.ReadArray<float>(screen_out, pixels * 4) : std::vector<float>();
    };
    // With --screen-noise-dump, each pixel's noise and the frames the cascades took it in (the first measure's).
    std::vector<float> noise_map, fallback_map;
    const auto deviation = [&](uint32_t every, double* median, double* p90, std::vector<float>* mean_light,
                                double* by_tile) {
      std::vector<double> sum(pixels, 0.0), sum_sq(pixels, 0.0), rgb(pixels * 3, 0.0);
      std::vector<uint32_t> samples(pixels, 0), fell(pixels, 0);
      for (uint32_t k = 0; k < kSamples; ++k) {
        for (uint32_t skip = 1; skip < every; ++skip) frame_light(false);
        const std::vector<float> v = frame_light(true);
        for (size_t p = 0; p < pixels; ++p) {
          if (v[p * 4 + 3] <= 0) continue;
          const double l = Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]);
          sum[p] += l;
          sum_sq[p] += l * l;
          for (int c = 0; c < 3; ++c) rgb[p * 3 + c] += v[p * 4 + c];
          ++samples[p];
          if (v[p * 4 + 3] >= 65536) ++fell[p];
        }
      }
      if (!screen_dump.empty() && noise_map.empty()) {
        noise_map.assign(pixels, -1.0f);
        fallback_map.assign(pixels, 0.0f);
        for (size_t p = 0; p < pixels; ++p) {
          fallback_map[p] = static_cast<float>(fell[p]);
          const double mean = sum[p] / std::max(1u, samples[p]);
          if (samples[p] == kSamples && mean > 0)
            noise_map[p] = static_cast<float>(std::sqrt(std::max(0.0, sum_sq[p] / kSamples - mean * mean)) / mean);
        }
      }
      if (mean_light != nullptr) {
        mean_light->assign(pixels * 4, 0.0f);
        for (size_t p = 0; p < pixels; ++p)
          if (samples[p] == kSamples) {
            for (int c = 0; c < 3; ++c) (*mean_light)[p * 4 + c] = static_cast<float>(rgb[p * 3 + c] / kSamples);
            (*mean_light)[p * 4 + 3] = 1;
          }
      }
      // Each 64 px tile's light (the mean of its counted pixels' means), for the measures against it below.
      const uint32_t tiles_y = (height + kTile - 1) / kTile;
      std::vector<double> tile_sum(size_t{tiles_x} * tiles_y, 0.0);
      std::vector<uint32_t> tile_count(tile_sum.size(), 0);
      const auto counted = [&](size_t p, size_t* tile) {
        *tile = size_t{static_cast<uint32_t>(p / width) / kTile} * tiles_x + (p % width) / kTile;
        return samples[p] == kSamples && fits[p] && (lit.empty() || (*tile < lit.size() && lit[*tile]));
      };
      for (size_t p = 0; p < pixels; ++p) {
        size_t t = 0;
        if (!counted(p, &t)) continue;
        tile_sum[t] += sum[p] / kSamples;
        ++tile_count[t];
      }
      std::vector<double> d, floored, against_tile;
      for (size_t p = 0; p < pixels; ++p) {
        size_t t = 0;
        if (!counted(p, &t)) continue;
        const double mean = sum[p] / kSamples, tile = tile_sum[t] / std::max(1u, tile_count[t]);
        const double deviation = std::sqrt(std::max(0.0, sum_sq[p] / kSamples - mean * mean));
        if (mean > 0) d.push_back(deviation / mean);
        if (tile > 0) {
          floored.push_back(deviation / std::max(mean, kTileFloor * tile));
          against_tile.push_back(deviation / tile);
        }
      }
      *median = Percentile(d, 0.5);
      *p90 = Percentile(d, 0.9);
      if (by_tile != nullptr) {
        by_tile[0] = Percentile(floored, 0.5);
        by_tile[1] = Percentile(floored, 0.9);
        by_tile[2] = Percentile(against_tile, 0.5);
        by_tile[3] = Percentile(against_tile, 0.9);
      }
    };
    for (uint32_t w = 0; w < warmup; ++w) frame_light(false);
    deviation(1, &result.noise_median, &result.noise_p90, nullptr, result.noise_by_tile);
    deviation(8, &result.drift_median, &result.drift_p90, &result.mean, nullptr);
    if (!screen_dump.empty() && !dump_name.empty()) {
      // Each pixel's noise beside what the screen probes kept at it (the last frame's history and cell maps), float32
      // channels a pixel in rows: the noise (-1 none), the light over the drift's samples (luminance), the frames of the
      // 32 the cascades took it in, the history's frames and spread, its distance (m; -1 none), an 8 x 8 and a 4 x 4
      // adaptive probe in its cell (1 or 0), its 64 px tile lamp-lit (1 or 0), the tests' scene holds it (1 or 0).
      const ff7rt::screen_probes::Layout layout = ff7rt::screen_probes::BufferLayout();
      const std::vector<uint32_t> words = gpu.ReadArray<uint32_t>(ff7rt::screen_probes::Buffer(),
                                                                  (layout.history_at + 2 * pixels * 16) / 4);
      const uint32_t parity = words[(layout.prev_at + 96) / 4] & 1;
      const size_t history = (layout.history_at + parity * pixels * 16) / 4;
      const uint32_t cells8 = (width + 7) / 8, cells4 = (width + 3) / 4;
      constexpr uint32_t kChannels = 10;
      std::vector<float> out(pixels * kChannels, 0.0f);
      const auto half = [](uint32_t h) {
        const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 31, mantissa = h & 1023;
        float v = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                                : std::ldexp(static_cast<float>(mantissa | 1024), static_cast<int>(exponent) - 25);
        return sign ? -v : v;
      };
      for (size_t p = 0; p < pixels; ++p) {
        const uint32_t x = static_cast<uint32_t>(p % width), y = static_cast<uint32_t>(p / width);
        const size_t t = size_t{y / kTile} * tiles_x + x / kTile;
        const uint32_t* h = words.data() + history + p * 4;
        float* o = out.data() + p * kChannels;
        o[0] = noise_map[p];
        o[1] = result.mean.empty() || result.mean[p * 4 + 3] <= 0
                   ? -1.0f
                   : static_cast<float>(Luminance(result.mean[p * 4], result.mean[p * 4 + 1], result.mean[p * 4 + 2]));
        o[2] = fallback_map[p];
        o[3] = half(h[1] >> 16);
        o[4] = half(h[2] >> 16);
        o[5] = half(h[2] & 0xFFFF);
        o[6] = words[(layout.map8_at / 4) + size_t{y / 8} * cells8 + x / 8] != 0xFFFFFFFFu ? 1.0f : 0.0f;
        o[7] = words[(layout.map4_at / 4) + size_t{y / 4} * cells4 + x / 4] != 0xFFFFFFFFu ? 1.0f : 0.0f;
        o[8] = !lit.empty() && t < lit.size() && lit[t] ? 1.0f : 0.0f;
        o[9] = fits[p] ? 1.0f : 0.0f;
      }
      const std::string path = screen_dump + "_" + dump_name + ".bin";
      std::ofstream f(path, std::ios::binary);
      f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size() * sizeof(float)));
      std::printf("  the screen probes' noise dump: %s (%u x %u, %u channels)\n", path.c_str(), width, height, kChannels);
    }
    ff7rt::screen_probes::Shutdown();
    return result;
  };
  const auto screen_noise_by_tile = [&](const char* what, const ScreenSteadiness& st) {
    std::printf("%s (reported): each pixel's deviation over 32 frames over the larger of its light and a tenth of its "
                "64 px tile's %.4f at the median, %.4f at the 90th percentile; over its tile's light %.4f, %.4f\n",
                what, st.noise_by_tile[0], st.noise_by_tile[1], st.noise_by_tile[2], st.noise_by_tile[3]);
  };
  // Stage B (check 5): the screen probes' passes timed (the mean of 16 frames, the median of 5), `hits` traced.
  const auto screen_cost = [&](uint32_t hits) {
    if (!ff7rt::screen_probes::Initialize(gpu.device, width, height, &error)) return -1.0;
    ff7rt::screen_probes::Settings settings = screen_settings();
    settings.hits = hits;
    constexpr uint32_t kStamps = ff7rt::screen_probes::kPasses + 1;
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kStamps, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(kStamps * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    std::vector<double> runs, pass_runs[ff7rt::screen_probes::kPasses];
    uint32_t g = 0;
    for (int r = 0; r < 6; ++r) {
      double ms = 0, pass_ms[ff7rt::screen_probes::kPasses] = {};
      for (uint32_t f = 0; f < 16; ++f) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->SetDescriptorHeaps(1, &scene.heap);
          ff7rt::probes::RecordBegin(list);
          ff7rt::gi::LightInputs li = in;
          li.frame = 11000 + g++;
          ff7rt::screen_probes::Record(list, li, settings, screen_out->GetGPUVirtualAddress(), queries);
          ff7rt::probes::RecordEnd(list);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, kStamps, stamps, 0);
        });
        const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, kStamps);
        const double to_ms = 1000.0 / static_cast<double>(ticks) / 16;
        ms += static_cast<double>(t[kStamps - 1] - t[0]) * to_ms;
        for (uint32_t k = 0; k < ff7rt::screen_probes::kPasses; ++k)
          pass_ms[k] += static_cast<double>(t[k + 1] - t[k]) * to_ms;
      }
      if (r == 0) continue;  // the first warms up
      runs.push_back(ms);
      for (uint32_t k = 0; k < ff7rt::screen_probes::kPasses; ++k) pass_runs[k].push_back(pass_ms[k]);
    }
    std::printf("  the screen probes' passes with %u traced hit(s), each (the median of 5): place %.3f, adapt 8 %.3f, "
                "adapt 4 %.3f, trace %.3f, harmonics %.3f, filter %.3f, integrate %.3f, remember %.3f ms\n",
                hits, Percentile(pass_runs[0], 0.5), Percentile(pass_runs[1], 0.5), Percentile(pass_runs[2], 0.5),
                Percentile(pass_runs[3], 0.5), Percentile(pass_runs[4], 0.5), Percentile(pass_runs[5], 0.5),
                Percentile(pass_runs[6], 0.5), Percentile(pass_runs[7], 0.5));
    stamps->Release();
    queries->Release();
    ff7rt::screen_probes::Shutdown();
    return Percentile(runs, 0.5);
  };
  const auto screen_light = [&](uint32_t frames) {
    std::vector<float> values;
    if (!ff7rt::screen_probes::Initialize(gpu.device, width, height, &error)) {
      std::printf("the screen probes: %s\n", error.c_str());
      return values;
    }
    ff7rt::screen_probes::Settings settings = screen_settings();
    settings.temporal = false;  // each frame its own: their sum converges
    for (uint32_t f = 0; f < frames; f += 8)
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        if (f == 0) {
          list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
          ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        ff7rt::probes::RecordBegin(list);
        list->SetDescriptorHeaps(1, &scene.heap);
        for (uint32_t g = f; g < std::min(f + 8, frames); ++g) {
          ff7rt::gi::LightInputs li = in;
          li.frame = 7000 + screen_frame_base + g;
          ff7rt::screen_probes::Record(list, li, settings, screen_out->GetGPUVirtualAddress());
        }
        ff7rt::probes::RecordEnd(list);
      });
    values = gpu.ReadArray<float>(screen_out, pixels * 4);
    ff7rt::screen_probes::Shutdown();
    // .w: the frames, + 65536 for each the cascades took the pixel in (screen_probes.hlsl, Integrate).
    screen_fallbacks.assign(pixels, 0.0f);
    for (size_t p = 0; p < pixels; ++p) {
      const float fell = std::floor(values[p * 4 + 3] / 65536.0f);
      screen_fallbacks[p] = fell;
      values[p * 4 + 3] -= fell * 65536.0f;
    }
    return values;
  };
  // The share of the frames the cascades took the pixels in, on the pixels of the tiles `lit` marks (all: empty).
  const auto fallback_share = [&](const std::vector<float>& values, const std::vector<uint8_t>& lit) {
    constexpr uint32_t kTile = 64;
    const uint32_t tiles_x = (width + kTile - 1) / kTile;
    double fell = 0, frames = 0;
    for (size_t p = 0; p < pixels; ++p) {
      const size_t t = size_t{static_cast<uint32_t>(p / width) / kTile} * tiles_x + (p % width) / kTile;
      if (values[p * 4 + 3] <= 0 || !fits[p] || (!lit.empty() && (t >= lit.size() || !lit[t]))) continue;
      fell += screen_fallbacks[p];
      frames += values[p * 4 + 3];
    }
    return frames > 0 ? fell / frames : 0.0;
  };
  const bool skip_ref = lamp_checks || diag_only;
  std::vector<float> ref, ref_long, ref_one;
  if (!skip_ref) {
    ref = run_reference(paths_pso);
    ref_long = run_reference(paths_long_pso);
    ref_one = run_reference(paths_one_pso);
  } else if (rr_only) {
    ref = run_reference(paths_pso);
  }
  if (bake && !ref.empty()) {
    const std::vector<uint8_t>& b = sample.expected(1);  // B: SampleGI's u1 (its u0 another bake)
    const uint32_t pitch = sample.width();
    const auto half = [](uint16_t h) {
      const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
      const float v = e == 0 ? std::ldexp(static_cast<float>(m), -24)
                      : e == 31 ? 0.0f
                                : std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
      return (h & 0x8000u) ? -v : v;
    };
    constexpr uint32_t kT = 64;
    const uint32_t tx = (width + kT - 1) / kT, ty = (height + kT - 1) / kT;
    std::vector<double> game_t(size_t{tx} * ty, 0.0), ref_t(game_t.size(), 0.0);
    std::vector<uint32_t> n_t(game_t.size(), 0);
    double game_all = 0, ref_all = 0;
    for (uint32_t j = 0; j < ref_h; ++j)
      for (uint32_t i = 0; i < ref_w; ++i) {
        const float* r = ref.data() + (size_t{j} * ref_w + i) * 4;
        const uint32_t x = i * kStep + kStep / 2, y = j * kStep + kStep / 2;
        const size_t p = size_t{y} * width + x, q = (size_t{y} * pitch + x) * 8;
        if (r[3] <= 0 || !fits[p] || q + 8 > b.size()) continue;
        uint16_t h[4];
        memcpy(h, b.data() + q, 8);
        const double g = Luminance(half(h[0]), half(h[1]), half(h[2]));
        const double t = scene.pre_exposure * Luminance(r[0], r[1], r[2]) / r[3];
        const size_t k = size_t{y / kT} * tx + x / kT;
        game_t[k] += g;
        ref_t[k] += t;
        ++n_t[k];
        game_all += g;
        ref_all += t;
      }
    std::vector<double> ratios;
    for (size_t k = 0; k < game_t.size(); ++k)
      if (n_t[k] >= 64 && ref_t[k] > 0) ratios.push_back(game_t[k] / ref_t[k]);
    std::printf("the bake over the reference: in %zu tiles %.2fx, %.2fx, %.2fx at the 10th, 50th, 90th percentiles; "
                "the sums %.2fx\n",
                ratios.size(), Percentile(ratios, 0.1), Percentile(ratios, 0.5), Percentile(ratios, 0.9),
                ref_all > 0 ? game_all / ref_all : 0.0);    if (!images.empty()) {  // the bake as the composite reads it (pre-exposed), <prefix>_bake.pfm
      std::vector<float> rgb(pixels * 3, 0.0f);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t q = (size_t{y} * pitch + x) * 8;
          if (q + 8 > b.size()) continue;
          uint16_t h[4];
          memcpy(h, b.data() + q, 8);
          for (int c = 0; c < 3; ++c) rgb[(size_t{y} * width + x) * 3 + c] = half(h[c]);
        }
      WritePfm(images + "_bake.pfm", width, height, rgb);
    }
  }

  // Per 64 x 64 tile with light (the reference's pixels ours covers), ours' luminance over the reference's and the
  // reference's mean luminance (to find the darkest): one entry a tile of the view, the same tile in every run.
  // Tile is defined in probes_test.hpp.
  const auto tiles_of = [&](const std::vector<float>& values, const std::vector<float>& reference,
                            const std::vector<uint8_t>* mask = nullptr) {
    constexpr uint32_t kTile = 64;
    const uint32_t tiles_x = (width + kTile - 1) / kTile, tiles_y = (height + kTile - 1) / kTile;
    std::vector<double> ours_tile(size_t{tiles_x} * tiles_y, 0), ref_tile(ours_tile.size(), 0);
    std::vector<uint32_t> count(ours_tile.size(), 0);
    for (uint32_t j = 0; j < ref_h; ++j)
      for (uint32_t i = 0; i < ref_w; ++i) {
        const float* r = reference.data() + (size_t{j} * ref_w + i) * 4;
        const uint32_t x = i * kStep + kStep / 2, y = j * kStep + kStep / 2;
        const float* v = values.data() + (size_t{y} * width + x) * 4;
        if (r[3] <= 0 || v[3] <= 0 || (mask != nullptr && (*mask)[size_t{y} * width + x] == 0)) continue;
        const size_t t = size_t{y / kTile} * tiles_x + x / kTile;
        ref_tile[t] += Luminance(r[0], r[1], r[2]) / r[3];
        ours_tile[t] += Luminance(v[0], v[1], v[2]) / v[3];
        ++count[t];
      }
    std::vector<Tile> tiles(ours_tile.size());
    for (size_t t = 0; t < ours_tile.size(); ++t)
      if (count[t] >= 64 && ref_tile[t] > count[t] * 1e-3)
        tiles[t] = {true, ours_tile[t] / ref_tile[t], ref_tile[t] / count[t]};
    return tiles;
  };
  const std::vector<Tile> tiles = skip_ref ? std::vector<Tile>() : tiles_of(light, ref),
                          one_tiles = skip_ref ? std::vector<Tile>() : tiles_of(one_light, ref);
  if (!skip_ref) {
    std::vector<double> ratios, references;
    for (const Tile& t : tiles)
      if (t.valid) {
        ratios.push_back(t.ratio - 1);
        references.push_back(t.reference);
      }
    const double p10 = Percentile(ratios, 0.1), median = Percentile(ratios, 0.5), p90 = Percentile(ratios, 0.9);
    // The darkest tenth of the tiles (by the reference), and there ours and one bounce over the reference (the same
    // tiles: one bounce covers the same pixels, its cascades placed alike).
    const double dark = Percentile(references, 0.1);
    std::vector<double> dark_ratios, dark_one;
    for (size_t i = 0; i < tiles.size(); ++i)
      if (tiles[i].valid && tiles[i].reference <= dark) {
        dark_ratios.push_back(tiles[i].ratio);
        if (one_tiles[i].valid) dark_one.push_back(one_tiles[i].ratio);
      }
    const double dark_median = Percentile(dark_ratios, 0.5), dark_one_median = Percentile(dark_one, 0.5);
    std::printf("1. against every bounce: in %zu tiles of 64 x 64 with light, ours over the reference minus 1 at the "
                "10th, 50th, 90th percentiles %+.3f %+.3f %+.3f; in the darkest tenth (%zu tiles) ours over the "
                "reference %.3f at the median\n",
                ratios.size(), p10, median, p90, dark_ratios.size(), dark_median);
    std::printf("3. every bounce counts: in the darkest tenth, one bounce over the reference %.3f at the median, every "
                "bounce %.3f (every pixel's, reported: the checks are on the pixels the tests' scene holds, below)\n",
                dark_one_median, dark_median);
    // The light past the sixth bounce: ours over the reference to 16 hits, in every tile and the same darkest tenth.
    const std::vector<Tile> long_tiles = tiles_of(light, ref_long);
    std::vector<double> long_ratios, long_dark, extra_dark;
    for (size_t i = 0; i < long_tiles.size(); ++i) {
      if (!long_tiles[i].valid) continue;
      long_ratios.push_back(long_tiles[i].ratio);
      if (tiles[i].valid && tiles[i].reference <= dark) {
        long_dark.push_back(long_tiles[i].ratio);
        extra_dark.push_back(tiles[i].ratio / long_tiles[i].ratio);  // the 16-hit reference over the 6-hit one
      }
    }
    std::printf("  past the sixth bounce: the reference to 16 hits over the brief's 6 at the median of the darkest "
                "tenth %.3f; ours over the 16-hit reference at the median %.3f, in the darkest tenth %.3f\n",
                Percentile(extra_dark, 0.5), Percentile(long_ratios, 0.5), Percentile(long_dark, 0.5));
    // One bounce against one bounce (paths ended at their first hit): where ours is off already with one bounce, the
    // pixels' reading of the probes is (their placing, visibility, interpolation); where only with every bounce, the
    // probes' light at their rays' hits is.
    const std::vector<Tile> one_one = tiles_of(one_light, ref_one), every_one = tiles_of(light, ref_one);
    std::vector<double> oo_all, oo_dark, gain_ref_dark, gain_ours_dark;
    for (size_t i = 0; i < one_one.size(); ++i) {
      if (!one_one[i].valid) continue;
      oo_all.push_back(one_one[i].ratio);
      if (tiles[i].valid && tiles[i].reference <= dark) {
        oo_dark.push_back(one_one[i].ratio);
        gain_ref_dark.push_back(every_one[i].ratio / tiles[i].ratio);     // reference every / reference one
        gain_ours_dark.push_back(every_one[i].ratio / one_one[i].ratio);  // ours every / ours one
      }
    }
    std::printf("  one bounce against one bounce: ours over the reference at the median %.3f, in the darkest tenth "
                "%.3f; there every bounce adds %.3fx to the reference's light, %.3fx to ours\n",
                Percentile(oo_all, 0.5), Percentile(oo_dark, 0.5), Percentile(gain_ref_dark, 0.5),
                Percentile(gain_ours_dark, 0.5));
  }
  // Checks 1 and 3 on the pixels whose surface the tests' scene holds: the same measures, a tile counted with at least
  // 64 of the reference's pixels there; the darkest tenth by those pixels' reference. `checked`: the default's (else
  // reported only).
  // Fitting is defined in probes_test.hpp.
  // "Every effect as NVIDIA intends", check 2 (NVIDIA's Ray Reconstruction guide, 3.5: samples independent across
  // pixels and frames): each frame's light (rgb over .w where .w is above 0) less the pixel's mean over the frames, its
  // luminance's Pearson correlation between a pixel and its right-hand neighbour, between a pixel and the one below,
  // and between a pixel's successive frames, on the pixels the tests' scene holds where every frame has light.
  const auto independence = [&](const char* what, const std::vector<std::vector<float>>& frames) {
    if (frames.size() < 2) return;
    const size_t n = frames.size();
    std::vector<float> lum(n * pixels, 0.0f), mean(pixels, 0.0f);
    std::vector<uint8_t> ok(pixels, 1);
    for (size_t f = 0; f < n; ++f)
      for (size_t p = 0; p < pixels; ++p) {
        const float* v = frames[f].data() + p * 4;
        if (!(v[3] > 0) || !fits[p]) {
          ok[p] = 0;
          continue;
        }
        const float l = static_cast<float>(Luminance(v[0] / v[3], v[1] / v[3], v[2] / v[3]));
        lum[f * pixels + p] = l;
        mean[p] += l / static_cast<float>(n);
      }
    const auto correlation = [&](int dx, int dy, int df) {
      double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0, count = 0;
      for (size_t f = 0; f + df < n; ++f)
        for (uint32_t y = 0; y + dy < height; ++y)
          for (uint32_t x = 0; x + dx < width; ++x) {
            const size_t p = size_t{y} * width + x, q = size_t{y + dy} * width + x + dx;
            if (!ok[p] || !ok[q]) continue;
            const double a = lum[f * pixels + p] - mean[p], b = lum[(f + df) * pixels + q] - mean[q];
            sa += a;
            sb += b;
            sab += a * b;
            saa += a * a;
            sbb += b * b;
            ++count;
          }
      if (count < 2) return 0.0;
      const double ca = saa - sa * sa / count, cb = sbb - sb * sb / count, cab = sab - sa * sb / count;
      return ca > 0 && cb > 0 ? cab / std::sqrt(ca * cb) : 0.0;
    };
    std::printf("  %s: its noise's correlation (%zu frames) with the pixel to the right %.3f, below %.3f, with the same "
                "pixel's next frame %.3f\n",
                what, n, correlation(1, 0, 0), correlation(0, 1, 0), correlation(0, 0, 1));
  };
  // `tiles_image`: with --images, <prefix>_<it>_tiles.pfm, a pixel a tile, ours over the reference (0 no tile).
  const auto fitting_report = [&](const char* what, const std::vector<float>& values, bool checked,
                                  const std::vector<float>* one_values = nullptr, const char* tiles_image = nullptr) {
    const std::vector<float>& one_src = one_values != nullptr ? *one_values : one_light;
    const std::vector<Tile> t = tiles_of(values, ref, &fits),
                            one_t = one_src.empty() ? std::vector<Tile>() : tiles_of(one_src, ref, &fits);
    std::vector<double> ratios, references, off;
    for (const Tile& x : t)
      if (x.valid) {
        ratios.push_back(x.ratio - 1);
        references.push_back(x.reference);
        off.push_back(std::fabs(x.ratio - 1));
      }
    if (!images.empty() && tiles_image != nullptr) {
      const uint32_t tiles_x = (width + 63) / 64, tiles_y = (height + 63) / 64;
      std::vector<float> rgb(size_t{tiles_x} * tiles_y * 3, 0.0f);
      for (size_t i = 0; i < t.size() && i < size_t{tiles_x} * tiles_y; ++i)
        for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = t[i].valid ? static_cast<float>(t[i].ratio) : 0.0f;
      WritePfm(images + "_" + tiles_image + "_tiles.pfm", tiles_x, tiles_y, rgb);
    }
    const double dark = Percentile(references, 0.1);
    std::vector<double> dark_ratios, dark_one;
    for (size_t i = 0; i < t.size(); ++i)
      if (t[i].valid && t[i].reference <= dark) {
        dark_ratios.push_back(t[i].ratio);
        if (i < one_t.size() && one_t[i].valid) dark_one.push_back(one_t[i].ratio);
      }
    std::printf("  %s, on the pixels the tests' scene holds: in %zu tiles ours over the reference minus 1 at the 10th, "
                "50th, 90th percentiles %+.3f %+.3f %+.3f; in the darkest tenth (%zu tiles) %.3f at the median, one "
                "bounce %.3f; a tile off the reference by %.3f at the median, %.3f at the 90th percentile\n",
                what, ratios.size(), Percentile(ratios, 0.1), Percentile(ratios, 0.5), Percentile(ratios, 0.9),
                dark_ratios.size(), Percentile(dark_ratios, 0.5), Percentile(dark_one, 0.5), Percentile(off, 0.5),
                Percentile(off, 0.9));
    const Fitting result = {Percentile(ratios, 0.1), Percentile(ratios, 0.5), Percentile(ratios, 0.9),
                            Percentile(dark_ratios, 0.5)};
    if (!checked) return result;
    const double p10 = Percentile(ratios, 0.1), median = Percentile(ratios, 0.5), p90 = Percentile(ratios, 0.9);
    const double dark_median = Percentile(dark_ratios, 0.5), dark_one_median = Percentile(dark_one, 0.5);
    check(ratios.size() > 100 && std::fabs(median) <= 0.10 && std::fabs(p10) <= 0.25 && std::fabs(p90) <= 0.25,
          "the probes are off the reference of every bounce (10% at the median, 25% at the 10th or 90th percentile)");
    check(dark_median <= 1.5, "the probes leak light into the darkest tiles (more than 1.5x the reference)");
    check(std::fabs(dark_median - 1) < std::fabs(dark_one_median - 1),
          "every bounce is no nearer the reference than one bounce where it is darkest");
    return result;
  };
  if (!skip_ref) fitting_report("1. and 3. the probes' own light (reported)", light, false);
  // The screen probes' stage A against step 1's gather with the same hits (their check 1: what the interpolation
  // costs), on the pixels the tests' scene holds, per tile.
  const auto against_gather = [&](const char* what, const std::vector<float>& values, const std::vector<float>& raw) {
    const std::vector<Tile> t = tiles_of(values, raw, &fits);
    std::vector<double> ratios;
    for (const Tile& x : t)
      if (x.valid) ratios.push_back(x.ratio - 1);
    std::printf("  %s over step 1's gather minus 1, in %zu tiles at the 10th, 50th, 90th percentiles %+.3f %+.3f %+.3f\n",
                what, ratios.size(), Percentile(ratios, 0.1), Percentile(ratios, 0.5), Percentile(ratios, 0.9));
  };
  std::vector<float> stage_a_screen;  // stage A's converged light, for stage C's AO question below
  if (!lamp_checks && gather) {
    const std::vector<float> raw = gather_raw();
    fitting_report("the screen probes' step 1, the light gathered at the pixels, the probes for the later bounces "
                   "(reported)",
                   place_gathered(raw), false);
    if (screen_frames > 0) {
      const std::vector<float> screen = screen_light(screen_frames);
      stage_a_screen = screen;
      fitting_report("the screen probes' stage A, converged (reported)", screen, false);
      against_gather("the screen probes' stage A", screen, raw);
      std::printf("  the screen probes' stage A: the cascades took %.2f%% of the pixel frames\n",
                  100 * fallback_share(screen, {}));
      const ScreenSteadiness st = screen_steadiness(160, {}, "day");
      std::printf("  the screen probes' stage B, the temporal filter on, the cascades on the add-on's schedule: each "
                  "pixel's light's deviation over its mean over 32 frames %.4f at the median, %.4f at the 90th "
                  "percentile; over 32 samples 8 frames apart %.4f, %.4f\n",
                  st.noise_median, st.noise_p90, st.drift_median, st.drift_p90);
      screen_noise_by_tile("  the screen probes' stage B", st);
      fitting_report("the screen probes' stage B, its light over those samples (reported)", st.mean, false);
      fitting_report("the screen probes' stage A again after those frames (the probes as they then stood; reported)",
                     screen_light(screen_frames), false);
      if (!gbv)
        std::printf("  the screen probes' passes (the median of 5 means of 16 frames): %.3f ms with one traced hit, "
                    "%.3f ms with two\n",
                    screen_cost(1), screen_cost(2));
    }
  }
  // "Every effect as NVIDIA intends" (docs/plan.md, stage 6): the RR form of the ambient light, each pixel's own ray a
  // frame (probes.hlsl, PixelLight, two traced hits, the cascades past them, as the add-on's schedule leaves them):
  // over --pixel-light frames against the reference (check 1), then 32 frames read one by one for its independence
  // (check 2), and its cost.
  ff7rt::probes_test::Context ctx{
      scene, gpu, check, in, game_in, every, game_schedule, width, height, pixels, ref_w, ref_h, pu, su, camera, pre,
      translated_camera, in.pre_exposure, frame, lamp_address, lamp_count, ref_lamp_address, ref_lamp_count,
      gbuffer_c_address, out, zeros, screen_out, nullptr, paths_pso, paths_one_pso, test_root, nullptr, error, gbv,
      images, lamps_dir, lamp_copies, gather, gather_hits, screen_frames, screen_diagnosis, screen_dump, floor_frames,
      floor_reach, floor_character_rays, floor_details, floor_first_dynamic, contact_frames, pixel_frames, pixel_hits,
      bounce_cache, pixel_lag, pixel_tag, character_flares, flares_only, character_rays, character_reach,
      restir_frames, restir_long, restir_trace, restir_dump, guided_frames, reflections, rr_frames, rr_frame_count,
      pt_frames, rr_upscaler, emissive_bin, rr_reflect_reach, rr_reflect_rays, rr_glossy_form, screen_along, rr_fake_motion,
      sword_test, emissive_test, rr_profile, argv[2], argv[5], argv[6], argv[7], fits, gbuffer_c, ssr_capture, view,
      facing, ref, ref_one, light, one_light, day_lamps, load_lamps, update, sample_light, probe_census, run_reference,
      gather_raw, place_gathered, gather_light, screen_settings, screen_steadiness, screen_noise_by_tile, screen_cost,
      screen_light, fallback_share, tiles_of, independence, fitting_report, against_gather, {}, {}, pso, bind_test,
      finish};
  ff7rt::probes_test::RunProbesPixelChecks(ctx);
  if (rr_only) return finish();
  // reference: h1 and h2 (a ray a pixel a frame, one or two traced hits, over 256 frames: the ratio of sums), along
  // (the cascades along the reflection), screen (the screen probes along it, 64 frames), and each pixel's own rays at a
  // rate by roughness, their sums kept over frames, as the game runs them (src/reflections.hpp), each over 256 frames,
  // with its noise over the next 32 frames and its cost; then "Reflections, the game form"'s check 2 (the game form
  // into an R16G16B16A16 texture holding the game's SSR as captured, against the tests' form) and its cost.
  {
    int rr_exit = 0;
    if (ff7rt::probes_test::RunProbesRrChecks(ctx, &rr_exit)) return rr_exit;
  }
  // The probes' build 5 (docs/plan.md): the AO's radius follows the probes' spacing (src/ao.hlsl's RadiusAt), the
  // add-on's own AO pass (tests/ao_trace.hpp) with it against the fixed 100 cm it took before. The light as the
  // composite shows it (src/composite_patch.hpp, kProbes: AO x multi-bounce x (AmbiguousLightB + m B)): the probes'
  // light times the AO converged and the composite's multi-bounce factor, max(1, (AO a + b) AO + c), Unreal's
  // AOMultiBounce over the AO (its DXIL, Kalm 14568: a = 2.0404 albedo - 0.3324, b = -4.7951 albedo + 0.6417, c =
  // 2.7552 albedo + 0.6903), the albedo G-buffer C's base colour (the composite's tex2317, read as sRGB; the
  // material's own AO aside), against the reference of every bounce.
  ff7rt::test::AoTrace ao_pass;
  if (!ao_pass.Initialize(gpu, &error)) {
    std::printf("the AO pass: %s\n", error.c_str());
    return 2;
  }
  const ff7rt::test::AoTrace::Scene ao_scene = {scene.heap, scene.Slot(0), in.tlas, in.records, in.uv_soup, in.masks,
                                                in.view,    width,         height};
  ID3D12Resource* ao_out = gpu.Uav(pixels * 4);
  constexpr uint32_t kAoEnvironment = 0x02;  // the environment alone, as the reference traces it (0: what casts)
  const auto ao_inputs = [&](bool spacing_rule, uint32_t rays, uint32_t frame, uint32_t mask) {
    ff7rt::screen::Inputs ao;
    ao.kind = ff7rt::screen::Kind::kAo;
    ao.ao_rays = rays;
    ao.ao_frame = frame;
    ao.ao_radius = 100.0f;  // ProbesAoRadius, before build 5
    ao.ao_trace_mask = mask;
    memcpy(ao.alpha_limits, in.alpha_limits, sizeof(ao.alpha_limits));
    if (spacing_rule) {
      ao.ao_probe_spacing_factor = ao_spacing;  // ProbesAoSpacing (its default 1.0; --ao-spacing)
      ff7rt::probes::CascadesForAo(ao.ao_probe_spacings, ao.ao_probe_reach, ao.ao_probe_z_shift);
    }
    return ao;
  };
  const auto ao_run = [&](bool spacing_rule, uint32_t rays, uint32_t frame, uint32_t mask) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ao_pass.Record(list, ao_scene, ao_inputs(spacing_rule, rays, frame, mask), ao_out->GetGPUVirtualAddress());
    });
    return gpu.ReadArray<float>(ao_out, pixels);
  };
  // Build 5's check 1, the near field unchanged: where the finest cascade alone serves a pixel's point (its reach less
  // the point's offset from the camera at least 2.5 cells each way, probes.hlsl's fade done), the AO with the rule is
  // the fixed 100 cm one's bit for bit (the same rays); and nowhere lighter (a longer radius only adds occlusion).
  if (!lamp_checks) {
    float rows[4][4] = {}, rect[4] = {};
    memcpy(rows, view.data() + FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD, sizeof(rows));
    memcpy(rect, view.data() + FF7RT_VIEW_RECT_MIN, 8);
    memcpy(rect + 2, view.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE, 8);
    const std::vector<uint8_t> raw =
        ff7rt::test::ReadFile(ff7rt::test::SceneDepthStem(argv[2]).string() + ".bin");
    const std::vector<float> fixed = ao_run(false, 32, 0, 0), rule = ao_run(true, 32, 0, 0);
    size_t near_pixels = 0, near_differ = 0, lighter = 0, far_pixels = 0;
    double far_fixed = 0, far_rule = 0;
    for (uint32_t y = 0; y < height && raw.size() >= pixels * 8; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        const size_t p = size_t{y} * width + x;
        float z = 0;
        memcpy(&z, raw.data() + p * 8, 4);
        if (!(z > 0)) continue;
        const double ndc[2] = {(x + 0.5 - rect[0]) / rect[2] * 2 - 1, 1 - (y + 0.5 - rect[1]) / rect[3] * 2};
        double h[4];
        for (int i = 0; i < 4; ++i) h[i] = ndc[0] * rows[0][i] + ndc[1] * rows[1][i] + z * rows[2][i] + rows[3][i];
        double edge = 1e30;
        for (int a = 0; a < 3; ++a) {
          const double offset = h[a] / h[3] - translated_camera[a];
          const int shift = a == 2 ? (offset >= 0 ? ff7rt::probes::kZShift[0] : -ff7rt::probes::kZShift[0]) : 0;
          edge = std::min(edge, (ff7rt::probes::kDims[a] / 2 - 2 + shift) - std::fabs(offset) / ff7rt::probes::kSpacing[0]);
        }
        if (rule[p] > fixed[p] + 1e-6f) ++lighter;
        if (edge >= 2.5) {
          ++near_pixels;
          near_differ += memcmp(&rule[p], &fixed[p], 4) != 0;
        } else {
          ++far_pixels;
          far_fixed += fixed[p];
          far_rule += rule[p];
        }
      }
    std::printf("build 5's 1. the near field: on %zu pixels the finest cascade alone serves, the AO with the probes' "
                "spacing differs from the fixed 100 cm one's on %zu; lighter than it anywhere on %zu; on the other %zu "
                "its mean %.3f against %.3f\n",
                near_pixels, near_differ, lighter, far_pixels, far_pixels > 0 ? far_rule / far_pixels : 0.0,
                far_pixels > 0 ? far_fixed / far_pixels : 0.0);
    check(near_pixels > pixels / 10 && near_differ == 0 && lighter == 0,
          "the AO with the probes' spacing is not the fixed 100 cm one's where the finest cascade alone serves");
  }
  // Build 5's check 2, the light as the composite shows it: the AO converged (4 runs of 32 rays a pixel), the
  // environment alone as the reference.
  check(gbuffer_c.size() >= pixels * 4, "no G-buffer C in the composite's dump: the light as the composite shows it");
  const auto as_composite = [&](const std::vector<float>& values, const std::vector<float>& ao) {
    std::vector<float> result = values;
    if (gbuffer_c.size() < pixels * 4) return result;
    for (size_t p = 0; p < pixels; ++p) {
      const double v = ao[p];
      for (int c = 0; c < 3; ++c) {
        const double s8 = gbuffer_c[p * 4 + 2 - c] / 255.0;  // B8G8R8A8
        const double albedo = s8 <= 0.04045 ? s8 / 12.92 : std::pow((s8 + 0.055) / 1.055, 2.4);
        const double ka = 2.0404 * albedo - 0.3324, kb = -4.7951 * albedo + 0.6417, kc = 2.7552 * albedo + 0.6903;
        result[p * 4 + c] *= static_cast<float>(v * std::max(1.0, (v * ka + kb) * v + kc));
      }
    }
    return result;
  };
  const auto ao_converged = [&](bool spacing_rule) {
    std::vector<float> mean(pixels, 0.0f);
    for (uint32_t f = 0; f < 4; ++f) {
      const std::vector<float> a = ao_run(spacing_rule, 32, f, kAoEnvironment);
      for (size_t p = 0; p < pixels; ++p) mean[p] += a[p] / 4;
    }
    return mean;
  };

  // The lamps' checks (--lamps; docs/plan.md, stage 5, "Lamps"), then the end: the rest is the day's.
  ctx.ao_out = ao_out;
  ctx.ao_pass = &ao_pass;
  ctx.as_composite = as_composite;
  ctx.ao_converged = ao_converged;
  if (lamp_checks) return ff7rt::probes_test::RunProbesLampChecks(ctx);
  if (!stage_a_screen.empty()) {
    // The screen probes' stage C (reported): their converged light as the composite would show it through the probes'
    // path (AO x multi-bounce x B, composite_patch's kProbes) with our AO at a short fixed radius, against none (kOurs:
    // B as it is): whether the detail a 16-pixel tile cannot hold wants an AO.
    for (const float radius : {25.0f, 50.0f, 100.0f}) {
      std::vector<float> mean(pixels, 0.0f);
      for (uint32_t f = 0; f < 4; ++f) {
        ff7rt::screen::Inputs ao = ao_inputs(false, 32, f, kAoEnvironment);
        ao.ao_radius = radius;
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ao_pass.Record(list, ao_scene, ao, ao_out->GetGPUVirtualAddress());
        });
        const std::vector<float> a = gpu.ReadArray<float>(ao_out, pixels);
        for (size_t p = 0; p < pixels; ++p) mean[p] += a[p] / 4;
      }
      const std::string what = "the screen probes' stage C, with a " + std::to_string(static_cast<int>(radius)) +
                               " cm AO as the probes' path shows it (reported)";
      fitting_report(what.c_str(), as_composite(stage_a_screen, mean), false);
    }
  }
  {
    fitting_report("as the composite shows it with the fixed 100 cm AO (build 4)", as_composite(light, ao_converged(false)),
                   false);
    const std::vector<float> ao = ao_converged(true), one_shown = as_composite(one_light, ao);
    if (!images.empty()) {  // the AO with the probes' spacing, converged: _ao.pfm (grey)
      std::vector<float> grey(pixels * 3);
      for (size_t p = 0; p < pixels; ++p) grey[p * 3] = grey[p * 3 + 1] = grey[p * 3 + 2] = ao[p];
      WritePfm(images + "_ao.pfm", width, height, grey);
    }
    const Fitting f = fitting_report("1. and 3. (build 5's 2.) as the composite shows it, the AO the probes' spacing",
                                     as_composite(light, ao), true, &one_shown);
    // Build 5's bounds, but at the 10th percentile the stage's 25% (build 6: without the hysteresis drop's upward
    // bias -22.5%) and the darkest tenth no higher than build 5's 1.086x.
    check(f.dark <= 1.09 && f.p90 <= 0.15 && f.p10 >= -0.25 && std::fabs(f.median) <= 0.06,
          "the light as the composite shows it is off the reference (the darkest tenth 1.09x, the 90th percentile +15%, "
          "the 10th -25%, the median 6%)");
  }
  // Build 5's check 3, the cost: the AO pass at the add-on's 2 rays a pixel, what casts (the add-on's), with the rule
  // and with the fixed 100 cm (timestamps, the mean of 16 runs each).
  {
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(2 * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    double ms[2] = {};
    for (int rule = 0; rule < 2; ++rule)
      for (uint32_t f = 0; f < 16; ++f) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
          ao_pass.Record(list, ao_scene, ao_inputs(rule != 0, 2, f, 0), ao_out->GetGPUVirtualAddress());
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
        });
        const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 2);
        ms[rule] += static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(ticks) / 16;
      }
    std::printf("build 5's 3. the AO pass at 2 rays a pixel on Kalm's view (%u x %u): with the probes' spacing %.3f ms, "
                "the fixed 100 cm %.3f ms\n",
                width, height, ms[1], ms[0]);
    if (gbv)
      std::printf("  (not judged under GPU-based validation: its timings spread more than the bound)\n");
    else
      check(ms[1] - ms[0] <= 0.15, "the AO with the probes' spacing costs more than 0.15 ms over the fixed 100 cm");
    queries->Release();
    stamps->Release();
  }
  ao_out->Release();

  // 2. Steady: the add-on's schedule for 8 frames, the light sampled after the 7th and the 8th.
  update(game_schedule, 7, camera);
  const std::vector<float> before = sample_light();
  update(game_schedule, 1, camera);
  std::vector<float> after = sample_light();
  // One frame's light against the frame before: the relative RMS and the 99.9th percentile of the pixels' relative
  // change, on every pixel with light and on those whose surface the tests' scene holds.
  struct Steadiness {
    size_t count = 0, count_fits = 0;
    double rms = 0, p999 = 0, rms_fits = 0, p999_fits = 0;
  };
  const auto steadiness = [&](const std::vector<float>& from, const std::vector<float>& to) {
    std::vector<double> relative, relative_fits;
    double sq = 0, ref_sq = 0, sq_fits = 0, ref_sq_fits = 0;
    for (size_t p = 0; p < pixels; ++p) {
      if (from[p * 4 + 3] <= 0 || to[p * 4 + 3] <= 0) continue;
      const double a = Luminance(from[p * 4], from[p * 4 + 1], from[p * 4 + 2]);
      const double b = Luminance(to[p * 4], to[p * 4 + 1], to[p * 4 + 2]);
      if (!(a > 0)) continue;
      relative.push_back(std::fabs(b - a) / a);
      sq += (b - a) * (b - a);
      ref_sq += a * a;
      if (fits[p] == 0) continue;
      relative_fits.push_back(std::fabs(b - a) / a);
      sq_fits += (b - a) * (b - a);
      ref_sq_fits += a * a;
    }
    Steadiness r;
    r.count = relative.size();
    r.count_fits = relative_fits.size();
    r.rms = ref_sq > 0 ? std::sqrt(sq / ref_sq) : 0;
    r.p999 = Percentile(relative, 0.999);
    r.rms_fits = ref_sq_fits > 0 ? std::sqrt(sq_fits / ref_sq_fits) : 0;
    r.p999_fits = Percentile(relative_fits, 0.999);
    return r;
  };
  {
    const Steadiness st = steadiness(before, after);
    std::printf("2. steady: one frame's light against the frame before on %zu pixels: relative RMS %.4f, the 99.9th "
                "percentile %.4f; on the %zu the tests' scene holds %.4f, %.4f\n",
                st.count, st.rms, st.p999, st.count_fits, st.rms_fits, st.p999_fits);
    check(st.count > pixels / 2 && st.rms <= 0.02 && st.p999 <= 0.10, "the probes' light is not steady");
  }
  std::vector<float> flicker;  // per pixel, the RMS relative change a frame over the pairs (--images)
  if (steady_pairs > 1) {  // the measure's spread between frames (--steady-pairs)
    std::vector<double> rms[2], p999[2], change_sq(pixels, 0.0);
    std::vector<uint32_t> changes(pixels, 0);
    std::vector<float> last = after;
    for (uint32_t k = 0; k < steady_pairs; ++k) {
      std::vector<float> now = after;
      if (k > 0) {
        update(game_schedule, 1, camera);
        now = sample_light();
      }
      const Steadiness st = steadiness(k > 0 ? last : before, now);
      const std::vector<float>& from = k > 0 ? last : before;
      for (size_t p = 0; p < pixels; ++p) {
        if (from[p * 4 + 3] <= 0 || now[p * 4 + 3] <= 0) continue;
        const double a = Luminance(from[p * 4], from[p * 4 + 1], from[p * 4 + 2]);
        const double b = Luminance(now[p * 4], now[p * 4 + 1], now[p * 4 + 2]);
        if (!(a > 0)) continue;
        change_sq[p] += (b - a) * (b - a) / (a * a);
        ++changes[p];
      }
      rms[0].push_back(st.rms);
      p999[0].push_back(st.p999);
      rms[1].push_back(st.rms_fits);
      p999[1].push_back(st.p999_fits);
      last = std::move(now);
    }
    after = last;
    flicker.assign(pixels, 0.0f);
    for (size_t p = 0; p < pixels; ++p)
      if (changes[p] > 0) flicker[p] = static_cast<float>(std::sqrt(change_sq[p] / changes[p]));
    for (int f = 0; f < 2; ++f) {
      const double p999_median = Percentile(p999[f], 0.5), p999_low = Percentile(p999[f], 0.0),
                   p999_high = Percentile(p999[f], 1.0), rms_median = Percentile(rms[f], 0.5);
      std::printf("  over %u pairs of frames, %s: relative RMS %.5f at the median; the 99.9th percentile %.4f at the "
                  "median, %.4f to %.4f\n",
                  steady_pairs, f == 0 ? "every pixel" : "the pixels the tests' scene holds", rms_median, p999_median,
                  p999_low, p999_high);
    }
  }

  // 4. Scrolling: the camera moved 7.3 of the finest cells along x over 32 frames.
  {
    const std::vector<float> settled = after;
    std::vector<float> last = after;
    double worst_step = 0;
    float moving[3] = {camera[0], camera[1], camera[2]};
    // The screen probes over the same scroll (--screen-probes, reported): their placing and rays fixed and each frame
    // its own, so a frame's step is the cascades' change as their rays' hits and the fallback read it (with or without
    // the fade between two cascades at a hit: screen_probes.hpp's hit_lookup).
    const bool screen_scroll = gather && screen_frames > 0;
    const auto screen_frame = [&]() {
      const bool placing = screen_fixed_placing, rays = screen_fixed_rays;
      screen_fixed_placing = screen_fixed_rays = true;
      std::vector<float> values = screen_light(1);
      screen_fixed_placing = placing;
      screen_fixed_rays = rays;
      return values;
    };
    std::vector<float> screen_last = screen_scroll ? screen_frame() : std::vector<float>{};
    std::vector<double> screen_p99, screen_median;
    const auto screen_step = [&](const std::vector<float>& from, const std::vector<float>& to, double share) {
      std::vector<double> steps;
      for (size_t p = 0; p < pixels; ++p) {
        if (!(from[p * 4 + 3] > 0) || !(to[p * 4 + 3] > 0)) continue;
        const double a = Luminance(from[p * 4], from[p * 4 + 1], from[p * 4 + 2]);
        const double b = Luminance(to[p * 4], to[p * 4 + 1], to[p * 4 + 2]);
        if (a > 0) steps.push_back(std::fabs(b - a) / a);
      }
      return Percentile(steps, share);
    };
    if (screen_scroll && screen_diagnosis) {
      // The measure's floor: the same frame twice, then a frame after one update of the cascades, the camera still.
      const std::vector<float> again = screen_frame();
      update(game_schedule, 1, camera);
      const std::vector<float> updated = screen_frame();
      update(game_schedule, 1, camera);
      const std::vector<float> updated2 = screen_frame();
      std::printf("  the screen probes' scroll measure's floor: the same frame twice, the step at the 99th percentile "
                  "%.4f; after one update of the cascades with the camera still %.4f, after another %.4f (the median "
                  "%.4f)\n",
                  screen_step(screen_last, again, 0.99), screen_step(again, updated, 0.99),
                  screen_step(updated, updated2, 0.99), screen_step(updated, updated2, 0.5));
      screen_last = updated2;
    }
    for (uint32_t f = 1; f <= 32; ++f) {
      moving[0] = camera[0] + 7.3f * ff7rt::probes::kSpacing[0] * static_cast<float>(f) / 32;
      update(game_schedule, 1, moving);
      if (screen_scroll) {
        std::vector<float> screen_now = screen_frame();
        screen_p99.push_back(screen_step(screen_last, screen_now, 0.99));
        screen_median.push_back(screen_step(screen_last, screen_now, 0.5));
        screen_last = std::move(screen_now);
      }
      const std::vector<float> now = sample_light();
      std::vector<double> steps;
      for (uint32_t j = 0; j < ref_h; ++j)
        for (uint32_t i = 0; i < ref_w; ++i) {
          const size_t p = size_t{j * kStep + kStep / 2} * width + i * kStep + kStep / 2;
          if (last[p * 4 + 3] <= 0 || now[p * 4 + 3] <= 0) continue;
          const double a = Luminance(last[p * 4], last[p * 4 + 1], last[p * 4 + 2]);
          const double b = Luminance(now[p * 4], now[p * 4 + 1], now[p * 4 + 2]);
          if (a > 0) steps.push_back(std::fabs(b - a) / a);
        }
      worst_step = std::max(worst_step, Percentile(steps, 0.99));
      last = now;
    }
    update(game_schedule, 256, moving);  // 64 updates of the finest probes, 32 of the others
    const std::vector<float> again = sample_light();
    std::vector<double> apart;
    for (size_t p = 0; p < pixels; ++p) {
      if (settled[p * 4 + 3] <= 0 || again[p * 4 + 3] <= 0) continue;
      const double a = Luminance(settled[p * 4], settled[p * 4 + 1], settled[p * 4 + 2]);
      const double b = Luminance(again[p * 4], again[p * 4 + 1], again[p * 4 + 2]);
      if (a > 0) apart.push_back(std::fabs(b - a) / a);
    }
    const double median_apart = Percentile(apart, 0.5);
    std::printf("4. scrolling 7.3 cells over 32 frames: the light's step a frame at the 99th percentile of the "
                "reference's pixels %.4f at most; after 256 more frames %.4f off the light before the move at the "
                "median (%.4f at the 90th percentile)\n",
                worst_step, median_apart, Percentile(apart, 0.9));
    if (screen_scroll)
      std::printf("  the screen probes over the scroll (their placing and rays fixed, each frame its own; reported): "
                  "their light's step a frame at the median pixel %.4f at the median frame, %.4f at most; at the 99th "
                  "percentile %.4f at the median frame, %.4f at most\n",
                  Percentile(screen_median, 0.5), Percentile(screen_median, 1.0), Percentile(screen_p99, 0.5),
                  Percentile(screen_p99, 1.0));
    check(worst_step <= 0.05, "the light steps more than 5% a frame while the probes scroll");
    check(apart.size() > pixels / 4 && median_apart <= 0.02, "the probes scrolled in did not converge to the same light");
    probe_census("after the scroll");
  }

  // The tests' key's modes (probes::Settings::sample_mode; in game for session 40's wedges along the deck's seams),
  // reported: the share of a pixel's probe weight behind its flat surface (mode 2's grey over its white), and DDGI's
  // every probe (mode 1) against the reference as check 1's (the default leaves those behind out where those in front
  // light the point).
  std::vector<float> every_probe, shown, shown_off;  // kept for --images
  {
    ff7rt::probes::Settings modes = game_schedule;
    modes.sample_mode = 1;
    update(modes, 1, camera);
    every_probe = sample_light();
    modes.sample_mode = 2;
    update(modes, 1, camera);
    shown = sample_light();
    modes.sample_mode = 3;  // the tests' own: the share of the trilinear weight on probes switched off (in geometry)
    update(modes, 1, camera);
    shown_off = sample_light();
    std::vector<double> off_shares;
    size_t any_off = 0;
    for (size_t p = 0; p < pixels; ++p)
      if (shown_off[p * 4 + 3] > 0) {
        const double v = Luminance(shown_off[p * 4], shown_off[p * 4 + 1], shown_off[p * 4 + 2]) / 2000.0;
        off_shares.push_back(v);
        any_off += v > 0.01;
      }
    std::printf("  probes switched off (in geometry) round a pixel: their share of its trilinear weight at the 90th "
                "percentile %.3f, the 99th %.3f; pixels with any %zu of %zu\n",
                Percentile(off_shares, 0.9), Percentile(off_shares, 0.99), any_off, off_shares.size());
    std::vector<double> shares;
    for (size_t p = 0; p < pixels; ++p)
      if (shown[p * 4 + 3] > 0) shares.push_back(Luminance(shown[p * 4], shown[p * 4 + 1], shown[p * 4 + 2]) / 2000.0);
    std::vector<double> references, ratios, dark_ratios;
    for (const Tile& t : tiles)
      if (t.valid) references.push_back(t.reference);
    const double dark = Percentile(references, 0.1);
    const std::vector<Tile> every_tiles = tiles_of(every_probe, ref);
    for (size_t i = 0; i < every_tiles.size(); ++i) {
      if (!every_tiles[i].valid) continue;
      ratios.push_back(every_tiles[i].ratio - 1);
      if (tiles[i].valid && tiles[i].reference <= dark) dark_ratios.push_back(every_tiles[i].ratio);
    }
    std::printf("the tests' key's modes: a pixel's probe weight behind its flat surface, its share at the median %.3f, "
                "the 90th percentile %.3f, the 99th %.3f; with every probe (DDGI's), ours over the reference minus 1 at "
                "the median %+.3f, in the darkest tenth %.3f at the median\n",
                Percentile(shares, 0.5), Percentile(shares, 0.9), Percentile(shares, 0.99), Percentile(ratios, 0.5),
                Percentile(dark_ratios, 0.5));
    fitting_report("every probe (DDGI's)", every_probe, false);
  }

  // Build 4's check 2, settling: the probes made again over the still scene; after 40 frames of the add-on's schedule
  // (10 updates of the finest probes, 5 of the others) the light against the converged light (`light`, 256 frames of
  // every probe), signed (below 0: still too dark) at the median, and its size at the median and the 90th percentile.
  {
    ff7rt::probes::Shutdown();
    if (!ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
      std::printf("the probes made again: %s\n", error.c_str());
      return 2;
    }
    give_day_lamps();  // the probes' upload ring made again: --day-lamps's lamps in it again
    update(game_schedule, 40, camera);
    const std::vector<float> early = sample_light();
    std::vector<double> signed_apart, apart;
    for (size_t p = 0; p < pixels; ++p) {
      if (light[p * 4 + 3] <= 0 || early[p * 4 + 3] <= 0) continue;
      const double a = Luminance(light[p * 4], light[p * 4 + 1], light[p * 4 + 2]);
      const double b = Luminance(early[p * 4], early[p * 4 + 1], early[p * 4 + 2]);
      if (!(a > 0)) continue;
      signed_apart.push_back((b - a) / a);
      apart.push_back(std::fabs(b - a) / a);
    }
    const double median_signed = Percentile(signed_apart, 0.5), median_apart = Percentile(apart, 0.5);
    std::printf("settling: the probes made again, after 40 frames of the add-on's schedule (10 updates of the finest) "
                "the light %+.4f off the converged at the median (its size %.4f at the median, %.4f at the 90th "
                "percentile)\n",
                median_signed, median_apart, Percentile(apart, 0.9));
    check(apart.size() > pixels / 4 && median_apart <= 0.03, "new probes settle too slowly (3% off after 10 updates)");
  }

  // 6. Cost: the add-on's schedule's parts, the rays, the blend and the sampling (timestamps, the mean of 16 frames).
  {
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(4 * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    double part_ms[3] = {}, one_bounce_ms = 0;
    constexpr uint32_t kTimed = 16;
    ff7rt::probes::Settings one_schedule = game_schedule;
    one_schedule.one_bounce = true;
    for (uint32_t f = 0; f < kTimed; ++f) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::probes::RecordBegin(list);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        ff7rt::probes::RecordTrace(list, in, camera, frame++, one_schedule);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        ff7rt::probes::RecordEnd(list);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
      });
      const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 2);
      one_bounce_ms += static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(ticks) / kTimed;
    }
    update(game_schedule, 64, camera);  // the probes as the add-on's schedule keeps them (one bounce's rays not blended)
    for (uint32_t f = 0; f < kTimed; ++f) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::probes::RecordBegin(list);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        ff7rt::probes::RecordTrace(list, in, camera, frame++, game_schedule);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        ff7rt::probes::RecordBlend(list, in);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2);
        ff7rt::probes::RecordSample(list, in, out->GetGPUVirtualAddress());
        ff7rt::compute::UavBarrier(list);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 3);
        ff7rt::probes::RecordEnd(list);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, stamps, 0);
      });
      const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 4);
      for (int i = 0; i < 3; ++i)
        part_ms[i] += static_cast<double>(t[i + 1] - t[i]) * 1000.0 / static_cast<double>(ticks) / kTimed;
    }
    std::printf("6. cost on Kalm (the mean of %u frames, the add-on's schedule: %u probes, %u rays): the rays %.3f ms, "
                "the blend %.3f ms, the sampling (%u x %u) %.3f ms; together %.3f ms (the rays without the probes' "
                "light at their hits: %.3f ms)\n",
                kTimed, ff7rt::probes::UpdatedCount(game_schedule), ff7rt::probes::UpdatedCount(game_schedule) * rays,
                part_ms[0], part_ms[1], width, height, part_ms[2], part_ms[0] + part_ms[1] + part_ms[2], one_bounce_ms);
    queries->Release();
    stamps->Release();
  }

  // Build 2's check 3, no light before the sky: the sky made again (its update count 0, so gi.hlsl's Level holds
  // first_sky, a default several times the fitted sky, until 32 votes: session 38's first press) and the probes made
  // again: 8 frames of the add-on's schedule change no probe and light no pixel; after the sky's 64 frames of
  // calibration (its first updates) the same 8 frames do.
  {
    ff7rt::gi::Shutdown();
    ff7rt::probes::Shutdown();
    if (!ff7rt::gi::Initialize(gpu.device, &error) ||
        !ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
      std::printf("our passes made again: %s\n", error.c_str());
      return 2;
    }
    give_day_lamps();  // the probes' upload ring made again: --day-lamps's lamps in it again
    in.sky_level = ff7rt::gi::LevelBuffer()->GetGPUVirtualAddress();
    const auto touched = [&]() {
      const std::vector<uint32_t> state = gpu.ReadArray<uint32_t>(ff7rt::probes::StateBuffer(), ff7rt::probes::kProbes * 8);
      uint32_t n = 0;
      for (uint32_t p = 0; p < ff7rt::probes::kProbes; ++p) n += state[p * 8 + 3] != 0 || state[p * 8 + 7] != 0;
      return n;
    };
    const auto lit = [&](const std::vector<float>& values) {
      size_t n = 0;
      for (size_t p = 0; p < pixels; ++p) n += values[p * 4 + 3] > 0;
      return n;
    };
    update(game_schedule, 8, camera);
    const uint32_t touched_before = touched();
    const size_t lit_before = lit(sample_light());
    if (!fit_sky() || !seed_if_unfitted()) return 1;
    const std::vector<uint32_t> updates = gpu.ReadArray<uint32_t>(ff7rt::gi::LevelBuffer(), 4);
    update(game_schedule, 8, camera);
    const uint32_t touched_after = touched();
    const size_t lit_after = lit(sample_light());
    std::printf("no light before the sky: with its update count 0, 8 frames of the probes touched %u probes and lit "
                "%zu pixels; after the sky's calibration (%u updates%s) the same touched %u and lit %zu\n",
                touched_before, lit_before, updates[3], sky_seeded ? ", seeded: no votes" : "", touched_after,
                lit_after);
    check(touched_before == 0 && lit_before == 0, "before the sky's first update the probes traced or lit");
    check(updates[3] > 0 && touched_after > 0 && lit_after > pixels / 4,
          "after the sky's first update the probes did not light the picture");

    // Build 3's check 2, the sky carried over (gi::SeedSky; the ini's LastSky in game): the sky and the probes made
    // again, the sky seeded with twice the fitted sky; after one frame of the sky's pass (the seed written, the
    // calibration's first votes) 8 frames of the probes touch probes and light at least a quarter of the pixels, and
    // the sky has moved at most 9.5% of the way (in log2) from the seed toward the fitted sky.
    ff7rt::gi::Shutdown();
    ff7rt::probes::Shutdown();
    if (!ff7rt::gi::Initialize(gpu.device, &error) ||
        !ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
      std::printf("our passes made again: %s\n", error.c_str());
      return 2;
    }
    give_day_lamps();  // the probes' upload ring made again: --day-lamps's lamps in it again
    in.sky_level = ff7rt::gi::LevelBuffer()->GetGPUVirtualAddress();
    const float seed[3] = {2 * sky[0], 2 * sky[1], 2 * sky[2]};
    ff7rt::gi::SeedSky(seed);
    if (!sky_frame(0)) return 1;
    const std::vector<float> seeded = gpu.ReadArray<float>(ff7rt::gi::LevelBuffer(), 4);
    uint32_t seeded_updates = 0;
    memcpy(&seeded_updates, &seeded[3], 4);
    update(game_schedule, 8, camera);
    const uint32_t touched_seeded = touched();
    const size_t lit_seeded = lit(sample_light());
    double least_left = 1;  // per channel log2(sky / fitted) over log2(seed / fitted) = 1: the share of the way left
    for (int c = 0; c < 3; ++c) least_left = std::min(least_left, std::log2(double{seeded[c]} / sky[c]));
    std::printf("the sky carried over: seeded with %.0f %.0f %.0f nits (twice the fitted), after one frame of the "
                "sky's pass %.0f %.0f %.0f (update count %u; of the way to the fitted sky in log2 at least %.3f "
                "left); 8 frames of the probes touched %u probes and lit %zu pixels\n",
                seed[0], seed[1], seed[2], seeded[0], seeded[1], seeded[2], seeded_updates, least_left,
                touched_seeded, lit_seeded);
    check(seeded_updates >= 1 && touched_seeded > 0 && lit_seeded > pixels / 4,
          "with a sky carried over the probes did not light from the first frames");
    check(least_left >= 1 - 0.095, "the first votes after a carried-over sky moved it more than 9.5% of the way");
  }

  // The drift (session 41: indoors the light drifted in slow waves, "like a gradual wave"; the probes' build 6): the sky
  // seeded back to the one the checks above used, the probes made again and converged as for check 1, then 256 frames
  // of the add-on's schedule with the view still, the light sampled every 8th (32 samples, about 4 s at the game's
  // rate); per pixel the std of its luminance over the samples over their mean, on the pixels the tests' scene holds:
  // at the median and the 90th percentile, and at the median in the darkest tenth's tiles (by the reference: the covered
  // places, the nearest to an interior). The probes' build 6's check 1: at most 0.48% at the median and 0.8% in the
  // darkest tenth's tiles (build 5, with the hysteresis dropped for a big change: 0.96% and 2.4%; session 41's bar).
  {
    ff7rt::gi::SeedSky(sky);
    if (!sky_frame(0)) return 1;
    ff7rt::probes::Shutdown();
    if (!ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) {
      std::printf("the probes made again: %s\n", error.c_str());
      return 2;
    }
    give_day_lamps();  // the probes' upload ring made again: --day-lamps's lamps in it again
    update(every, 256, camera);
    std::vector<double> sum(pixels, 0.0), sum_sq(pixels, 0.0);
    std::vector<uint32_t> samples(pixels, 0);
    constexpr uint32_t kSamples = 32;
    for (uint32_t k = 0; k < kSamples; ++k) {
      update(game_schedule, 8, camera);
      const std::vector<float> v = sample_light();
      for (size_t p = 0; p < pixels; ++p) {
        if (v[p * 4 + 3] <= 0) continue;
        const double l = Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]);
        sum[p] += l;
        sum_sq[p] += l * l;
        ++samples[p];
      }
    }
    // The darkest tenth's tiles, by the reference over the pixels the scene holds (as fitting_report finds them).
    constexpr uint32_t kTile = 64;
    const uint32_t tiles_x = (width + kTile - 1) / kTile;
    const std::vector<Tile> t = tiles_of(light, ref, &fits);
    std::vector<double> references;
    for (const Tile& x : t)
      if (x.valid) references.push_back(x.reference);
    const double dark = Percentile(references, 0.1);
    std::vector<double> drift, drift_dark;
    for (size_t p = 0; p < pixels; ++p) {
      if (samples[p] != kSamples || fits[p] == 0) continue;
      const double mean = sum[p] / kSamples;
      if (!(mean > 0)) continue;
      const double relative = std::sqrt(std::max(0.0, sum_sq[p] / kSamples - mean * mean)) / mean;
      drift.push_back(relative);
      const size_t ti = size_t{static_cast<uint32_t>(p / width) / kTile} * tiles_x + (p % width) / kTile;
      if (ti < t.size() && t[ti].valid && t[ti].reference <= dark) drift_dark.push_back(relative);
    }
    std::printf("the drift: over 32 samples 8 frames apart of the add-on's schedule, each pixel's light's std over its "
                "mean, on %zu pixels the tests' scene holds: %.4f at the median, %.4f at the 90th percentile; in the "
                "darkest tenth's tiles (%zu pixels) %.4f at the median\n",
                drift.size(), Percentile(drift, 0.5), Percentile(drift, 0.9), drift_dark.size(),
                Percentile(drift_dark, 0.5));
    check(!drift.empty() && Percentile(drift, 0.5) <= 0.0048 && Percentile(drift_dark, 0.5) <= 0.008,
          "the probes' light drifts (0.48% at the median, 0.8% in the darkest tenth's tiles)");
    if (every.adaptive_hysteresis)  // probes build 7's 1.: no higher than build 6's (0.0041 and 0.0059 as printed)
      check(Percentile(drift, 0.5) <= 0.00415 && Percentile(drift_dark, 0.5) <= 0.00595,
            "with the texels' own hysteresis the light drifts more than build 6's (0.41% at the median, 0.59% in the "
            "darkest tenth's tiles)");
  }

  // Probes build 7's 3., 4. and 5. (docs/plan.md), each texel's hysteresis from its updates' spread against build 6's
  // fixed one, from probes converged alike (every probe 256 times, then 64 frames of the add-on's schedule):
  //   3. a change of light: the sun's colour x1.5 at once, then the add-on's schedule; at every 8th frame the median
  //      over the pixels (those whose light moves more than 5%) of the share of the change done (against probes
  //      converged under the new sun); the frames until it reaches 90%, at most build 6's;
  //   4. no bias: the converged light within 1% of build 6's at the median of the tiles;
  //   5. the cost: the probes' passes at most 0.03 ms more (timestamps, the mean of 16 frames each).
  if (every.adaptive_hysteresis) {
    ff7rt::probes::Settings fixed_every = every, fixed_schedule = game_schedule;
    fixed_every.adaptive_hysteresis = fixed_schedule.adaptive_hysteresis = false;
    if (one_bounce_diagnosis) {
      every.one_bounce = game_schedule.one_bounce = fixed_every.one_bounce = fixed_schedule.one_bounce = true;
      std::printf("(probes build 7's checks below with one bounce: a diagnosis)\n");
    }
    const auto converged = [&](const ff7rt::probes::Settings& e, const ff7rt::probes::Settings& g) {
      ff7rt::probes::Shutdown();
      if (!ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) return false;
      give_day_lamps();
      update(e, 256, camera);
      update(g, 64, camera);
      return true;
    };
    const ff7rt::gi::LightInputs base_in = in;
    // The light under the brighter sun, converged (the end of the change).
    for (float& c : in.sun_color) c *= 1.5f;
    if (!converged(fixed_every, fixed_schedule)) return 2;
    const std::vector<float> brighter = sample_light();
    in = base_in;
    const auto frames_to_90 = [&](const ff7rt::probes::Settings& e, const ff7rt::probes::Settings& g,
                                  std::vector<float>* converged_light) {
      if (!converged(e, g)) return -1;
      const std::vector<float> before = sample_light();
      if (converged_light != nullptr) *converged_light = before;
      for (float& c : in.sun_color) c *= 1.5f;
      int found = -1;
      for (int f = 8; f <= 1600 && found < 0; f += 8) {
        update(g, 8, camera);
        const std::vector<float> now = sample_light();
        std::vector<double> done;
        for (size_t p = 0; p < pixels; ++p) {
          if (!fits[p] || before[p * 4 + 3] <= 0 || brighter[p * 4 + 3] <= 0 || now[p * 4 + 3] <= 0) continue;
          const double b = Luminance(before[p * 4], before[p * 4 + 1], before[p * 4 + 2]);
          const double a = Luminance(brighter[p * 4], brighter[p * 4 + 1], brighter[p * 4 + 2]);
          const double n = Luminance(now[p * 4], now[p * 4 + 1], now[p * 4 + 2]);
          if (!(b > 0) || std::fabs(a - b) < 0.05 * b) continue;
          done.push_back((n - b) / (a - b));
        }
        if (!done.empty() && Percentile(done, 0.5) >= 0.9) found = f;
      }
      in = base_in;
      return found;
    };
    std::vector<float> fixed_light, adaptive_light;
    const int fixed_frames = frames_to_90(fixed_every, fixed_schedule, &fixed_light);
    const int adaptive_frames = frames_to_90(every, game_schedule, &adaptive_light);
    std::printf("probes build 7's 3. a change of light (the sun x1.5): 90%% of it at the median pixel after %d frames "
                "with each texel's own hysteresis, %d with build 6's fixed one (-1: not within 1,600)\n",
                adaptive_frames, fixed_frames);
    check(adaptive_frames > 0 && fixed_frames > 0 && adaptive_frames <= fixed_frames,
          "with the texels' own hysteresis the light follows a change of light more slowly than build 6's");
    const std::vector<Tile> t = tiles_of(adaptive_light, ref, &fits), u = tiles_of(fixed_light, ref, &fits);
    std::vector<double> ratios;
    for (size_t i = 0; i < t.size() && i < u.size(); ++i)
      if (t[i].valid && u[i].valid && u[i].ratio > 0) ratios.push_back(t[i].ratio / u[i].ratio - 1);
    std::printf("probes build 7's 4. no bias: the converged light with each texel's own hysteresis over build 6's minus "
                "1 at the 10th, 50th, 90th percentiles of %zu tiles %+.4f %+.4f %+.4f\n",
                ratios.size(), Percentile(ratios, 0.1), Percentile(ratios, 0.5), Percentile(ratios, 0.9));
    check(!ratios.empty() && std::fabs(Percentile(ratios, 0.5)) <= 0.01,
          "the texels' own hysteresis moves the converged light (more than 1% at the median)");
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(2 * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    const auto timed = [&](const ff7rt::probes::Settings& g) {
      double ms = 0;
      for (uint32_t f = 0; f < 16; ++f) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->SetDescriptorHeaps(1, &scene.heap);
          ff7rt::probes::RecordBegin(list);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
          ff7rt::probes::RecordTrace(list, in, camera, frame++, g);
          ff7rt::probes::RecordBlend(list, in);
          ff7rt::probes::RecordSample(list, in, out->GetGPUVirtualAddress());
          ff7rt::compute::UavBarrier(list);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
          ff7rt::probes::RecordEnd(list);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
        });
        const std::vector<uint64_t> st = gpu.ReadArray<uint64_t>(stamps, 2);
        ms += static_cast<double>(st[1] - st[0]) * 1000.0 / static_cast<double>(ticks) / 16;
      }
      return ms;
    };
    // Five of each, interleaved, and their medians: one timing alone spreads as much as the bound (probes build 9's
    // runs: build 6's code timed twice in one run 1.007 and 0.980 ms).
    std::vector<double> fixed_runs, adaptive_runs;
    for (int r = 0; r < 5; ++r) {
      fixed_runs.push_back(timed(fixed_schedule));
      adaptive_runs.push_back(timed(game_schedule));
    }
    const double fixed_ms = Percentile(fixed_runs, 0.5), adaptive_ms = Percentile(adaptive_runs, 0.5);
    std::printf("probes build 7's 5. the cost (the mean of 16 frames, the add-on's schedule; the median of 5, "
                "interleaved): the probes' passes %.3f ms with each texel's own hysteresis, %.3f ms with build 6's (its "
                "five %.3f-%.3f ms)\n",
                adaptive_ms, fixed_ms, Percentile(fixed_runs, 0), Percentile(fixed_runs, 1));
    if (gbv)
      std::printf("  (not judged under GPU-based validation: its timings spread more than the bound)\n");
    else
      check(adaptive_ms - fixed_ms <= 0.03, "the texels' own hysteresis costs the probes more than 0.03 ms");
    queries->Release();
    stamps->Release();
  }

  if (!images.empty()) {
    for (const auto& [name, values] : {std::pair<const char*, const std::vector<float>*>{"_probes.pfm", &light},
                                       std::pair<const char*, const std::vector<float>*>{"_one_bounce.pfm", &one_light},
                                       std::pair<const char*, const std::vector<float>*>{"_every_probe.pfm", &every_probe}}) {
      std::vector<float> rgb(pixels * 3, 0.0f);
      for (size_t p = 0; p < pixels; ++p)
        for (int c = 0; c < 3; ++c) rgb[p * 3 + c] = scene.pre_exposure * (*values)[p * 4 + c];
      WritePfm(images + name, width, height, rgb);
    }
    std::vector<float> share(pixels * 3, 0.0f), reference(size_t{ref_w} * ref_h * 3, 0.0f);
    for (size_t p = 0; p < pixels; ++p)
      for (int c = 0; c < 3; ++c) share[p * 3 + c] = shown[p * 4 + c] / 2000.0f;
    WritePfm(images + "_behind.pfm", width, height, share);
    for (size_t p = 0; p < pixels; ++p)
      for (int c = 0; c < 3; ++c) share[p * 3 + c] = shown_off.empty() ? 0.0f : shown_off[p * 4 + c] / 2000.0f;
    WritePfm(images + "_off.pfm", width, height, share);
    for (size_t p = 0; p < size_t{ref_w} * ref_h; ++p)
      if (ref[p * 4 + 3] > 0)
        for (int c = 0; c < 3; ++c) reference[p * 3 + c] = scene.pre_exposure * ref[p * 4 + c] / ref[p * 4 + 3];
    WritePfm(images + "_reference.pfm", ref_w, ref_h, reference);
    std::vector<float> depth_rgb(pixels * 3, 0.0f);
    for (size_t p = 0; p < pixels && p < our_depth.size(); ++p)
      for (int c = 0; c < 3; ++c) depth_rgb[p * 3 + c] = our_depth[p];
    WritePfm(images + "_our_depth.pfm", width, height, depth_rgb);
    if (!facing.empty()) WritePfm(images + "_facing.pfm", width, height, facing);
    if (!flicker.empty()) {
      std::vector<float> flicker_rgb(pixels * 3, 0.0f);
      for (size_t p = 0; p < pixels; ++p)
        for (int c = 0; c < 3; ++c) flicker_rgb[p * 3 + c] = flicker[p];
      WritePfm(images + "_flicker.pfm", width, height, flicker_rgb);
    }
  }

  return finish();
}
