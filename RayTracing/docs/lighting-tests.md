# Lighting development tests

[Current status](state.md) · [Offline regression cases](../../docs/development.md#offline-lighting)

| Question | Evidence |
|---|---|
| Does the rail behind Rufus darken before reconstruction? | [Three raw comparisons](#the-rail-behind-rufus) |
| Why did the boots glow in the mine? | [Downward sky misses](#light-from-the-mine-shaft) |
| How do I measure the first flash after a cut? | [First distinct image at the inn](#the-first-distinct-image-at-the-inn) |
| What do Red XIII's flame and Barret's gun light? | [Character glow](#character-glow-in-gameplay) |
| What changes when the camera moves? | [Faces and cuts](#faces-hair-and-camera-cuts), [dense rooms](#dense-rooms-and-moving-cameras), [flight](#chapter-12-flight) |
| How do water contacts behave? | [River](#chapter-12-river-contacts-2026-12-30), [shoreline](#shoreline-fade-2026-12-29), [material reuse](#water-material-reuse-2026-12-29) |
| Which foliage casts shadows? | [Moving vegetation in 0.0.12](#moving-vegetation-in-0012), [Gongaga grass and wind in 0.0.9](#gongaga-grass-detail-and-wind-in-009), [Native grass in 0.1.8](#native-grass-sampling-in-018), [Mask coverage](#environment-mask-coverage-2026-12-29), [palm motion](#costa-palms-in-wind-2026-12-29), [wind](#wind-and-the-traced-silhouette-2026-12-29) |
| How can I reproduce a result? | [Replay](#replaying-the-december-23-captures), [mode checks](#final-mode-checks), [RR recovery](#recovery-when-ray-reconstruction-stops) |

All scene measurements here are local to a Steam build, one RTX 5070 Ti
and one 4K HDR display. Keep the recordings and game data private.
These are engineering trials during development. See [state](state.md)
for the delivery build and remaining limits.

The [archive](archive/lighting-tests-20261223.md) holds the measurements of the light that
followed the bake, up to 2026-12-23.

## Flight timings for 0.0.16

The [setup guide](setup.txt) gives the average and slowest 1% rates.
Local 0.1.0-rc.3 ZIP `49599e9226784a71`, extracted add-on
`a161a187603f744f`, build `52f98d50+`. These are digest prefixes.
Keep the full hashes with the [flight table](../../tools/measurements/flight_table.py)
and the local archives. A working copy does not establish release provenance.

Each of the 27 fresh Chapter 12 launches used the same device profile on
a 16 GB RTX 5070 Ti at 3840 × 2160, 240 Hz, HDR, RenoDX and DLSS Performance.
FG was off. All nine modes used a 237 FPS ceiling. Measure from 3 to 146
seconds using PresentMon with no video recording. Reverse the first
round for the second, then change the order for the third. The largest
spread in the three average rates of any lighting mode was 0.34 FPS.
The stock reconstruction hints control is useful here. With lighting
off it ran at 144.5 FPS compared with 118.1 on Auto. Both keep the other
parts of the mod loaded.

All 18 lighting runs had the cabin lead-in, 21 cuts in the interval,
RR on both views with Auto selecting F and runtime 310.9.16.0.
The medians of the sampled triangle counts ranged from 7.91 to 8.47
million. These give coarse coverage checks. They cannot verify every
individual object. PresentMon reported hardware composed independent
flip throughout. DXGI reported up to 12,909 MiB in use by the process
and at least 1,094 MiB available within its budget across 140 to 142
samples per lighting run. These are sampled values, including game
resources. The budget can change.

| Lighting mode | Add-on GPU time across runs (ms) | One-second intervals below 30 FPS per run |
| --- | ---: | ---: |
| Shadows and AO | 3.82 | 0 |
| Shadows and AO, Quality | 5.03–5.05 | 0 |
| PT Performance | 8.46–8.52 | 0–1 |
| Full RT Performance | 8.48–8.51 | 0 |
| PT Quality | 12.72–12.73 | 8–11 |
| Full RT Quality | 12.15–12.22 | 15–16 |

The last column counts whole one-second bins anchored to the start of
measurement. During seconds 36–40, RT Quality repeatedly fell below
30. In the first two runs the GPU was busy for 40.0 and 39.3 ms per
frame around second 40. The nearest one-second reports put character
and fine detail lighting at 18.3 and 17.8 ms within the total add-on
cost of 27.4 and 27.1 ms. This is a cut sequence. Count ordinary play
separately.

The 333.61 ms present interval in the first PT run at 92.04 s remained
in the reported rates. The two repeats peaked at 91.10 and 78.54 ms.
PresentMon's GPU busy and display events can lag the matching present.
The longest gap in a separate clock-instrumented run was at 42.36 s.
It lasted 161.34 ms with 21.04 ms busy, about 100 ms of GPU waiting,
3.38 ms in measured callbacks and no BLAS build. Near the cut at 36.01 s
a different 75.93 ms gap had 62.34 ms busy. The latter includes grid,
geometry cuts and detail lighting. These are two different observations.
Neither identifies the cause of the original 334 ms hitch.

A second diagnostic paired queue clock calibrations with 350 Hz CPU
sampling on the same replay. The first sample around 42 s did not
reproduce the stall. Sampling 69–97 s on a new launch covered 1,189
of 1,205 frames. Eight took at least 18 ms longer than the 23.4 ms
median. GPU completion times bracketed a gap from 93.035 to 93.160 s,
124.89 ms busy. Within it the instrumented diffuse and detail intervals
accounted for 2.39 and 0.34 ms. Only those two intervals were recorded
there. The main thread also waited on rendering and Reflex in these
slow frames. A complete queue trace is still needed to attribute the
rest. Keep these instrumented runs out of the performance table.

### First gameplay and F2 checks

Two independent gameplay launches with the flight package and graphics
profile used 92-second PresentMon windows, trimming three seconds at
each end. The PT meadow route faced −141° at −10° pitch and walked
forward four seconds. Start the pans at (137312, −48531, 7521) cm.
The river route used shadows and AO on the Chapter 12 river save,
starting with a short left turn. Pause six seconds, pan 420 mouse
steps at one count per step, pause four seconds and pan back. Each
step takes 10 ms. Repeat in the other direction and then at two
counts per step for 470 steps. These two short tests vary both
scene and mode.

| Scene | Rendered FPS | Slowest 1% | Slowest whole second | Peak usage (MiB) |
| --- | ---: | ---: | ---: | ---: |
| Grasslands meadow | 36.09 | 30.86 | 33 | 11,196 |
| Bronco river | 89.26 | 60.24 | 66 | 10,719 |

Four more launches in Kalm used [the F2 replay](../../tools/check_lighting_key.py)
with four presses per session and 1920 × 1080 input to 3840 × 2160.
All four passed the transition checks. The two HDR sessions with
RenoDX loaded 310.9.16.0 in PT and the backed-up stock 310.3.0.0 in
full RT. Without RenoDX, test HDR starting with lighting off and
shadows and AO selected, then SDR starting in PT. Check the actual
loaded runtime and the Windows HDR state during each test. The
launcher verified the original display state, runtime files, add-on,
settings and saves after closing each session. This does not test a
missing RR runtime or a display change while the game is running.

### Gameplay timing with the lining check

Unfilmed PT Performance on the extracted local 0.1.0-rc.5 add-on
`322a2c8c01046544`. Use the flight machine, graphics and device profile,
with FG off. Start on each save, wait 16 seconds and repeat the meadow
pan pattern from the loaded camera. The next pair uses four counts
for 280 steps. Use the same 92-second timing window with three seconds
trimmed on either side.

| Location | FPS | Slowest 1% | Slowest second | Peak process MiB | Matched frames |
| --- | ---: | ---: | ---: | ---: | ---: |
| Gongaga jungle | 38.36 | 32.94 | 36 | 11,584 | 3,259 |
| Ship hall | 46.14 | 41.98 | 44 | 8,813 | 3,911 |
| Mythril Mine | 46.61 | 41.29 | 44 | 10,635 | 3,963 |
| Costa promenade | 49.72 | 41.15 | 44 | 10,397 | 4,213 |
| Costa shallows | 45.26 | 37.07 | 40 | 10,435 | 3,841 |
| Kalm inn | 50.75 | 42.23 | 46 | 10,828 | 4,302 |
| Cosmo Canyon inn | 47.41 | 39.62 | 44 | 10,963 | 4,021 |

PresentMon warned about lost ETW events on these pan runs and on the
two earlier short routes. This also occurred with input tracking off.
For an independent rate check, restrict both sources to complete
renderer counter intervals inside the timing window. [Frame delivery](../../tools/measurements/frame_delivery.py)
found identical counts of rendered frames and observed screen changes
for each route. The rates look consistent. Treat individual timing
tails as provisional. Kalm needed the dry-start test. It saw water
only after turning towards the windows. All 7,200 sampled RR
evaluations had guides and none fell back. These are short camera
turns. They do not measure traversal or combat.

## Comparing lighting

Use the same save, camera and display settings for each comparison.
The original-lighting control has the mod loaded and Ray Reconstruction
running. Take two controls before the variants and one at the end.
With the analysis Python, run `RayTracing/tools/lighting_compare.py
FOLDER rt pt --out light.json` on the named 4K steps. For a route
with multiple views add e.g. `--prefix bridge_`. Capture with
`scale=1`. The script converts HDR10 PQ to linear luminance before
averaging frames. A 16 by 16 pixel tile must retain its pattern as
well as agreeing within 0.06 stop across the three controls. Inspect motion separately.
Look at the images for subtitle changes, water, moving people and
cutscene shadows before drawing conclusions from those counts.

Use the capture controls in [settings](settings.md) to isolate the
bake, local reflections and direct lights. A game-only control keeps
all three. The composite replay tests on real pixels that the game's own
irradiance goes through unchanged and that ours, with the add-on's marker,
takes the material's AO alone (an eye's is 1).

### Where the original lighting remains

Source audit for 0.1, using the [character light captures](#character-glow-in-gameplay)
as a control. Check the pass that writes each term, since changing the
brightness of the finished image changes several of them together.

* In [the composite](../src/gpu/composite_patch.cpp), the normal traced
  path selects our diffuse irradiance where the B alpha marker exceeds
  1.5. It applies the material's own occlusion and colour response. The
  game's probe dimmer and screen-space occlusion do not multiply that
  term. The separate `AmbiguousLightB` contribution keeps its original
  shading. In the mine, RenderDoc event 12987 in frame 12266 writes
  actual tail light to both ambiguous-light targets. Removing either
  input unconditionally would lose authored light.
* [The sky measurement](../src/atmosphere/shown_sky.hlsl) samples the
  visible sky and undoes pre-exposure. The game still supplies the sun,
  local light parameters and exposure. [Lamp selection and falloff](../src/lamps/lamp_lift.cpp)
  use the exposure reference white. Emissive sampling uses the
  [pre-light image](../src/lamps/lamp_scan.hlsl). A change in exposure
  can change the effective strength or reach of a source.
* [The indoor response](../src/indirect/probes_eye.hlsli) samples rays
  around the camera and relates the illumination to the game's exposure.
  [Daylight and lamp compensation](../src/lighting/day_light.hlsli) use
  that result. A dark room can therefore respond to the original exposure
  even when the diffuse probe colour has been replaced.
* Untagged pixels retain the original diffuse product. Shadows and AO
  alone leave the game's indirect light in place. This is also the
  fallback if tracing cannot run. The optional sky blend in
  [reflections](../src/water/reflections.hpp) defaults off. A
  [water miss](../src/water/water_patch.cpp) can still use the original
  environment capture, and the last 16 cm along the view ray blend into
  the scene under the water.

This identifies the dependencies in the normal shaders. It does not
measure the contribution of every retained light in every location.

## Faces, hair and camera cuts

- **Cuts.** `tools/cut_film.py` films the thirteen face shots of the
  Chapter 12 cabin, each from its first frame. The game's own film is
  the control for level and grain. Compare the same millisecond after
  the cut, not the same frame number. Look at skin, brows, eyes and hair
  at full size: a sheet shrunk to fit hides single black pixels.
- **One face for as long as needed.** `cleared_ship.sav` opens in the
  main menu, a live close-up of Cloud in the scene's own light. Combat
  Settings (`down*2 enter`) shows each of the party the same way, `e` for
  the next: Barret, Tifa, Aerith, Red XIII, Yuffie, Cait Sith. In the main
  menu itself `e` does nothing. `tools/drive.py open ... --save
  build/test_saves/cleared_ship.sav` holds it open, `film=` compares any
  number of settings on the same face, and `cut=N` simulates a cut.
  `--ini NpcMotion/RayReconstructionGuideKey=75` with `k*7` shows what
  Ray Reconstruction is given.
- **The same pose for many settings.** In the world `c` opens the commands
  menu, which slows the scene almost to a stop. Cloud's hair stays within a
  few pixels over a dozen films. Look at each picture before boxing an edge.
- **A step of a film is on its own.** The capture sequence counts frames
  and settling in presents, and each step starts from the session's
  settings with its own crop. Name the whole lighting in every step
  (`path_traced`, `gi`, `reflections`), or a step that names one
  toggle shows the session's mode with that toggle.

### Party portraits

For a repeatable hair and fur comparison run the shared analysis Python
from the repository root, once per build. Keep one lighting mode for
the whole recording.

```
python tools/compare_film.py record FOLDER pt party --seconds 40 --gain 2 --addon BUILD
python tools/measurements/moving_grain.py FOLDER --party
```

The cleared ship save starts in the menu. At four seconds the route
selects Combat Settings, then advances with E every five seconds from
second ten. Verify the portrait order in each film before comparing
numbers. A missed input would put a different character in the box.
Check the selection flare, head turns, light changes and individual
strands at full resolution. A different head angle can affect the
measurements even when the same character is in view.

Each sample starts at second 7, 12, 17, 22, 27, 32 or 37 and lasts
1.5 seconds. The boxes in `moving_grain.PORTRAITS` use native 4K pixels.
Motion estimation uses an 816×816 crop around each box. The report
shows median brightness, median fine detail and the median and p95
change of that detail after following motion. Require at least 45
distinct pairs, no gap over four ticks and no cut. Reject black or
frozen samples. Compare against repeated runs of the same build before
attributing changes to a shader.

PT Adaptive, 2026-12-30, local `heli-1230/party-*` runs in B, A, A2,
B2 order. A uses Resolve from 8c29392 and B includes the opaque patch
change in 3c13854. All four films showed the expected party in order.

| Portrait | A p95 | A2 | B | B2 |
| --- | ---: | ---: | ---: | ---: |
| Cloud | 1.14 | 1.31 | 1.03 | 1.22 |
| Barret | .72 | .60 | .66 | .83 |
| Tifa | 1.82 | 1.93 | 1.71 | 2.17 |
| Aerith | 1.40 | 1.42 | 2.14 | 1.34 |
| Red XIII | .89 | .75 | .74 | .76 |
| Yuffie | 1.40 | 1.32 | 1.32 | 1.37 |
| Cait Sith | 1.10 | 1.04 | 1.05 | 1.18 |

At full size, Red XIII's tail flame crossed the old shoulder sample
and Cait Sith's crown moved in and out of the old head sample. Measure
the lower shoulder and cheek instead, using the same films. Red XIII's
median detail was 5.86 and 5.81 before, 6.20 and 6.04 after. Cait
Sith's was 3.09 and 2.94 before, 2.88 and 2.90 after. The high change
readings on Tifa and Aerith did not repeat.

In a separate diagnostic film (`party-debug`), replace the opacity
view's output with white where `g_noise != 0 && OpaquePatch(p, own_id)`,
blue at the covered fraction elsewhere. Aerith's ribbon and Yuffie's
straps showed up white. No measured box had a luma code over 150 in
this run. The visible hair and fur in these samples still took the
ordinary blend. This checks the menu, not a sunlit traversal.

### Character glow in gameplay

A bright pixel on a weapon tells us about the material. Use a second
surface to test the light it gives off. Check the game's secondary light,
the traced lamp list and emissive sampling separately.

**Red XIII.** In RenderDoc frame 12266 (Mythril Mine), event 12987
writes orange light to `AmbiguousLightATexture` and `AmbiguousLightBTexture`.
In 20426 (cabin) the corresponding event is 7293. Both have an 8 m
cutoff and red to green ratio of 7.53 with no blue. This is the
[secondary light from the tail](recon.md#what-the-cast-is-lit-by-2026-12-24).
Frame 15965 in Corel uses the same shader, ratio and radius at event
12228. Its center projects outside the frame behind Red, about
2.1 m from the visible collar. The second target has positive changes
on 613,640 pixels, including fur and ground. The effect is strongest
near the source.

Run `tools/rdc/replay_ambient.py` on the respective ambient dumps.
In check 2b, `composite_test` compares the RGB changes from removing
t11 and t12 with the main diffuse input zero, marked and unmarked.
693,158 pixels in the mine and 1,794,668 in the cabin became brighter
in both shaders with the light present. No channel's change differed
by more than 1/512 of the largest absolute channel value across the
four runs. Checking alpha alone would miss a loss of color.

For the measurements below run `composite_test --shown` twice.
Supply black diffuse and reflection images both times. In the second
run use a separate manifest with black textures at t11 and t12.
Subtract the second `_ours.pfm` from the first and measure Rec. 709
luminance. These are linear values before subsurface
scattering and display mapping. The signal is faint in the mine.

| Frame | Receiver at 1920×1080, right and bottom excluded | Mean increase |
| --- | --- | ---: |
| 12266 | Coat (510,899)–(581,1042) | 0.0024 |
| 12266 | Floor (702,978)–(840,1029) | 0.0002 |
| 20426 | Barret's upper arm (1414,361)–(1495,446) | 0.635 |
| 20426 | Seat (1189,305)–(1236,442) | 0.049 |

**Barret.** The strip on the gun in 20426 has color on 381 of 423
bright sample pixels in scene color 2371 at event 7292, before any
of the recorded local lights draw into that texture. A separate sample
of 376 casing pixels has zero. Reconstruct positions with the same view
and depth 2287. Of the six distinct positions in 21 light draws the
closest is still 2.58 m away, at the orange light.

In 4K HDR10 PT gameplay in Corel, hold the party near the Seaside Inn
at heading −144°, pitch −10°. Record the turquoise panel with
`emissive` set to 1, 0, 0, 1. Each take waits 159 renders and records
32 frames at every second render. The panel averaged 533 nits.
On the lip below it the mean change in (G + B) / 2 − R was +0.028 nits.
Repeating the same setting varied by 0.073 nits on average. Barret's
trousers showed −0.003 against 0.008. This is a daylight screen test.
The switch affects multiple sources, reflections and injection. It
cannot isolate every contribution in the bounce cache.

Match `LampLog=3` to film timestamps with the recorded counter frequency.
Across all 128 gun frames and 96 tail frames the largest time gap was
2.55 ms. The nearest projected lamp centers were at least 269 and 704 pixels
from the respective regions. No inferred lamp appeared. This list omits
the separate orange pass. Keep that pass and avoid adding a duplicate.
A moving flame beside a neutral wall and the gun in a dark room remain
useful tests.

**Cloud.** In Corel frame 15965, scene color 2404 at event 11971
contains 1,261 pixels with a positive RGB channel. Of these, 1,186
belong to the sword. In Gongaga at heading 35°, pitch −10°, all 96
held frames contained a green detection in the sword region. The
scanner kept the original position as Cloud walked away.

Replay the raw detections through the [existing fixture test](recon.md#the-circle-beside-clouds-sword-in-the-main-menu-2026-12-29)
with `lamps_replay.exe --found FOLDER 4096`. Supply the white level in
nits from the session log. The recording contains positions, colors,
timestamps and cuts, with no exposure. The tool assumes constant white
and default lamp settings. Count records by scan key before filtering,
then check the color that `KeptList::given()` would send to the GPU.

In `h13-forest2`, key 1 at (10876, 248688, 3330) cm had 9,444
detections in 9,564 updates. **Zero** of its 9,444 output records
had positive luminance. The five other detected keys also stayed dark.
As a positive control, replace only the color of the first 120 key 1
records in a separate copy with RGB (1, 0.75, 0.5) times the original
green. All 120 then give light.

The blade edge averaged 249 display nits. Toggle emissive sampling in
the same order as in Corel, waiting at least 1,500 renders on each
change. Sample the trousers beside the blade and the rock to its left.
On both surfaces the change in G − (R + B) / 2 was −0.001 nits. The
repeat differences were 0.005 and 0.008 nits. No green pool was evident.
This check leaves the material's own glow and the existing filter intact.

## Rooms and caves by day

- **Two saves for the two ways it can go wrong.** `ch3_mine.sav`: a cave whose gate lets in
  too much of the day, worst right after the load, while the scene is not whole. Film it
  before the camera moves, then after one turn round. `kalm_inn.sav`: a room whose windows
  let in too little. Look out of its windows first, or the street is missing its houses and
  the room is too bright. `tools/drive.py` has `face=HEADING` and `tilt=PITCH` for views that
  come back exactly.
- **Give it time.** The probes take 1,500 presents to settle after a switch of the mode. A change
  of `bounced` or `eye` alone is there at once.
- **Compare in nits, not on the picture.** Film `pt_debug` 201326592 (no light), 167772160 (an
  even 300 nits), then the light in question. In a box on a surface the
  light is 300 x (picture - none) / (even - none). Haze, dirty panes and the surface's own
  colour drop out.
- **Offline** `fit_seen` makes the places by hand. `probe_memory` holds how fast the probes
  forget and that they know which part of their light is the day's, `shown_sky` the sky under a
  sun, under clouds and as the picture shows it, `light_shape` the sheen against brute force, `shown_light`
  what a surface shows of our light, `lamp_draws` that the lamps drawn by lot add up to all of
  them, also where they are held to what people may have, and that they gleam as brute force
  says, `lamp_scan` that what glows in a picture is found at its place and strength, and the
  others of its kind with it, `player_lighting` both modes whole and how far the eye adjusts.
- **A saved room from any camera** without the game: `tools/rdc/room_view.py`, on the left the
  day as it is, on the right as an eye used to the room sees it.
- **How still that room's light stands, and how soon it follows:** `probes_test --view-drift` (how far the bounce cache's
  cells and the picture wander while nothing changes) and `--view-change lamps=0.2`, `hidden=0.2` (the same, nothing told
  of it) or `sun=0.1` (the light still to come after 8 to 512 frames). `replay_scene.py` passes both on.

### Light from the mine shaft

The left boot and right wall in the starting view of `ch3_mine.sav`
looked lit from below. The light persisted through idle motion. In a held
PT frame, taking the day's contribution out of indirect lighting
(`day=3`) took the median boot sample from 112.75 to 0.47 display nits
and the rock from 182.84 to 0.63. With the game's lighting the same
samples measured 0.44 and 0.33. Halving bounced light left the lamp on
but nearly halved the light on those surfaces.

**Geometry check.** A diagnostic version of `depth_check.hlsl` launched
96 directions from each depth sample, 6 cm back toward the camera.
In the rock box, 20 samples, the median point had four misses of 48
downward directions and none of 48 upward, with the level alone and
with the whole scene. The boot samples themselves had no escapes on
that grid. The check shows how light can enter the shaft. The boots can receive
that light indirectly.

**Cause.** The sky model gives a ray escaping below the horizon the
radiance of distant sunlit ground. The level leaves space under the rock
open all the way out. The probes and secondary rays brought that light
back up. Switching off the lower hemisphere for diagnosis removed the
glow. Open locations need that ground contribution.

**Change in 0.0.14.** Only on a downward miss, look vertically up from
24 m along the ray for opaque level geometry within 100 m. Under cover,
omit the distant ground. Moving geometry and cutouts cannot trigger the
test. Sky above the horizon, actual surface hits, lamp strength and
exposure settings stay as before. This is one visibility sample.
Large overhangs can still shade an open edge, and an uncovered hole
can still let in light. The log now includes measured eye factors
below one when looking out of a dark room.

**Held comparison.** Keep the first camera, heading 137°, pitch −10°.
Freeze the clock before the party walks on. Use PT Performance, 4K HDR
and frame generation off. Allow 180 renders initially and at least 1,500 after each
change. Take the median of six frames, every second present, in boxes
(2259,784)–(2270,813), (2750,670)–(2800,726) and (2500,420)–(2570,442).
The lamp box includes its casing. Boot samples depend on the pose.

| Test | Boot | Rock | Lamp |
|---|---:|---:|---:|
| Original | 101.50 | 179.04 | 18.64 |
| Lower hemisphere off | 1.28 | 3.20 | 18.72 |
| Check at 6 m | 0.77 | 2.79 | 18.49 |
| Check at 1.5 m | 0.72 | 2.62 | 18.66 |
| Check at 24 m | 0.71 | 2.52 | 18.59 |
| Original again | 105.62 | 175.99 | 18.58 |

With equal waits and capture sizes, the time between first presents
was 33.469 s entering the 6 m step and 33.457 s returning to the old
shader. This includes the render loop and capture. A separate GPU
timing in open country is still needed. In the same held mine test,
27 one-second reports per setting between 29 and 2 seconds before
each capture gave median GPU times of 10.058 ms for the add-on with
the 6 m check and 10.058 ms on switching back. The indirect pass was
7.805 and 7.806 ms. Both settings used the diagnostic binary.

**Rejected 6 m build.** In the first combined build PT measured
0.61, 2.54 and 18.60 after 180 renders and
0.64, 2.53 and 18.57 after another 1,512. Look toward the exit
(−21°, 0°), turn all the way around and return. In the visible
opening (850,740)–(1210,1020), the medians were 669, 671 and 671
nits before the turn, after it and after a further 1,300 renders.
The previous build gave 676, 675 and 675. The camera returned within
two degrees across runs. The entrance is still very bright.

In the same 6 m build RT measured 0.53, 2.56 and 18.17
nits after 190 renders and 0.53, 2.53 and 18.18 after a further
1,512. The gate measured 676. Of 4,603 RT lighting frames, 23 used
game lighting on geometry mismatches. PT used our geometry in all
7,684 lighting frames. All 3,600 RT and 7,200 PT sampled Ray
Reconstruction evaluations ran without fallback.

**Why 24 m.** In the synthetic room of `probe_memory`, the ceiling
can still be above a point 6 m from the ray origin on a clear path
through the window. The room is 10.7 m wide. This dimmed daylight
from below the window centre and changed the direction of the light.
Measure the mean angular error at 721 probes at least 2 m from the
window. The existing maximum is 12°. The 24 m check cleared this room
and still suppressed the mine leak. A larger room can still defeat
that approximation.

| Setting | Narrow window, nits | Wide window, nits | Direction error |
|---|---:|---:|---:|
| Prior build | 2.206 | 8.146 | 7.8° |
| 6 m | 1.697 | 6.305 | 24.4° |
| 24 m | 2.205 | 8.146 | 7.8° |

The 24 m step in the same held diagnostic measured 10.073 ms for
the add-on and 7.815 ms for indirect lighting, compared with 10.058
and 7.806 after switching back.

**24 m in the combined build.** In PT, the first samples at 180
renders were 0.51, 2.48 and 18.46 nits for the boot, rock and lamp.
After 1,512 more they were 0.53, 2.52 and 18.66. In the initial
0.0.13 capture they were 112.75, 182.84 and 18.65.
The gate measured 675.46 nits at −20.8° and 672.45 at −22.0°
after turning. It stayed at 672.45 after 1,300 more renders.
Of 7,598 PT lighting frames, 18 used game lighting on a geometry
mismatch. All 7,200 sampled reconstruction evaluations succeeded.
Two water binds used the game pipeline while the clones compiled.

In RT the same three boxes measured 1.06, 2.67 and 18.03 nits at
190 renders and 1.06, 2.47 and 18.14 after 1,512 more. The first
box overlapped the floor in this pose. The other boot at (2328,787)–(2342,811)
was 0.49 nits both times. The gate measured 671.05. The game
covered 15 mismatches in 4,532 frames. All 3,600 sampled
reconstruction evaluations succeeded.

**Regression.** `fit_seen_test --part player` varies only the lower
hemisphere while tracing from a wall, in the open, under a ceiling
and at its outside edge. On the old shader all three received the same
light from below. The new shader kept the same open and outside sums
and measured zero from below under the roof.

### Cabin roof and portholes

In the Chapter 12 flight, compare the first two presents of
shots 14–27. Arm the recorder at the penultimate interval in
`check_cabin.FIRST_SHOT`. At 4K, DLSS Performance, PT and
frame generation off, the shadow rays use a 1920 × 1080 grid.
Use the first present at each cut for the ray counts below.

In RenderDoc frame 20426 all seven aircraft draws cull backs
and use counterclockwise fronts. Export post-VS positions for
events 6654, 6658, 6662, 6666, 6952, 6956 and 6960. Undo the
view projection and transform the hits into the same space
with the aircraft's root transform. The sun direction at
event 7447 is (−0.49954, 0.59533, 0.62932). Draw 6662 includes
the side panes. Draw 6666 includes the upper shell.

In a private build evaluate a longer reach and the current
`ThroughCrack` on the same direct sun rays. Keep the ordinary
image. The change tested the back of a one-sided lining up
to 36 cm past the receiver instead of 4 cm. Keep the four
offsets at 18 cm and the original test of nearby moving
surfaces. Record the share of sun each pixel would lose.
In a second flight also record the last changed ray per
pixel, its origin and direction in object space, the
committed distance, instance, geometry and primitive. For
each listed hit check that the reconstructed intersection
falls in the corresponding RenderDoc triangle.

| Shot | Changed pixels checked | Where the last changed ray crossed |
| --- | ---: | --- |
| 20, two roof strips | 2,172 | Draw 6666 |
| 24, behind Barret | 3,235 | Draw 6666, primitives 3106–3122 |
| 25, behind Aerith | 6,035 | Draw 6666 |
| 26, pilot's seat | 7,993 | Draw 6662, primitive 7 |

The seat patch is inside (795, 775)–(968, 982). The extra
shadow there would cut off real window light. On shot 24
none of the changed pixels were marked as body. This test
does not account for every bright fleck on Barret's collar.

On those recorded rays also check for a back of the same
section alongside the ray at all four offsets. None of
the 7,993 seat samples passed. Only 610, 1,937 and 4,033
of the three roof groups passed. Partial coverage of a
bright line could leave a broken edge. We rejected the uniform
extension. Event and primitive numbers identify the evidence
in this capture only.

### Requiring a lining across the receiver

In local candidate rc.5 (add-on SHA-256 beginning `322a2c8c0104`),
test the extra distance only on non-body direct sun rays. When
one of the two sides needs the extra reach, look for the same
second section of the hull instance beside the *receiver* on
both sides of that same axis. The intersections must straddle
the receiver and their midpoint must be within 9 cm of it.
A section beside just one side of a window is insufficient.
The short test, local lamps and bounce rays keep their old rules.
The GPU fixture in `lighting_sanity.hpp` compares a continuous
lining with two different sections at the same distances.

A separate shader instrumented the decision at 1920 × 1080.
A receiver test alone would change 51,583 bright pixels in
shot 15. Requiring evidence at both the hull and the receiver
changed zero there. It changed 2,162, 3,226 and 4,421 bright
pixels in shots 20, 24 and 25, none marked as body. The pilot's
seat box in shot 26 had no bright changes. These are diagnostic
counts above 0.01 lost direct sun, before reconstruction.

Check the result in separate 4K HDR recordings of the same flight,
one per build and mode, DLSS Performance with FG off. Locate each
cut by the largest frame change near its log timestamp. Use the
distinct presents through tick 60 at 60 Hz, omitting the first
three presents for the medians. Count native video luma samples
above the indicated 8-bit code in each box. Half pixels in the
table are medians. These values depend on the recorder's transfer
function and gain (1 here).

| Window | Left, top, width, height | Above | PT rc.3 → rc.5 | RT rc.3 → rc.5 |
| --- | --- | ---: | ---: | ---: |
| Switches, 15 | 2280, 0, 1560, 1300 | 130 | 558173 → 558181 | 553318.5 → 552839 |
| Two roof strips, 20 | 2100, 270, 1660, 300 | 130 | 6357 → 860.5 | 6311 → 853.5 |
| Behind Barret, 24 | 2660, 50, 1180, 362 | 130 | 9762.5 → 188 | 9797 → 191 |
| Upper gap behind Aerith, 25 | 240, 200, 1080, 352 | 90 | 5690.5 → 5501 | 5699 → 5527 |
| Lower gap behind Aerith, 25 | 240, 1130, 1080, 208 | 90 | 12108.5 → 505 | 12050 → 531 |
| Pilot's seat, 26 | 1550, 1480, 420, 544 | 180 | 34276 → 34854 | 34257 → 34313.5 |

The long stripes shrink to small bright ends. The upper gap
behind Aerith remains. Window light still moves across the
seat. In shadows and AO on rc.5 the two roof boxes in shots
20 and 24 had medians of 830 and 182 above 130.

Check Barret separately before the subtitles arrive. Through
tick 49 in shot 24 the left and right collar boxes
(20,920)–(740,1680) and (2020,1150)–(2656,1790) never exceeded
60 in the four PT and full RT films. Between them, in the chest
box (1010,1500)–(1820,1970), up to 19 pixels exceeded 60 in
a single old RT image and four in the new one. Neither PT run
had any. This small difference between runs does not establish
a change in body lighting. Inspect the chest again with the
subtitles hidden over the full shot.

### The first distinct image at the inn

Chapter 2, shots five and six. Performance, HDR10 at 3840 × 2160.
The 0.0.13 control logged two displayed frames per render. The shader
trials requested one with the generated frame weight set to zero.
For the floor in a full frame use
`tools/chapter_tour.py specks FOLDER --cut 5 --box 24,1360,1360,1950 --distinct`.
The first two presents in one take were identical in that box. Comparing
0 to 1 missed all 256 small spots visible comparing 0 to 2. The new
option keeps the first index in each run of identical PQ samples.
It reports the two actual present indices. A completely repeated crop
has no comparison. Leave the option off to see every pair.

Count a pixel if its PQ luminance exceeds the brightest pixel in a
25 × 25 neighbourhood in the next image by more than 0.05. The new
`px>100` column counts those over 0.10. Both include large patches.
The separate spot count uses the same small connected regions as
`film.py`. In the 0.0.13 take, 3,649 pixels on the floor exceeded
0.05 and 650 exceeded 0.10. At the next transition it was 29 and 4.

**Where to look.** Counters in an RT build at the first render of
shot five counted 197,060 floor samples before reconstruction. All
used the shared diffuse and rough reflection path. Flagging either
weighted luminance above 0.5 after applying pre-exposure gave 12,465
paths. Of these, 346 escaped directly to the sky, 126 escaped on a
later bounce and 7,761 hit static geometry with cached lighting.
The counts describe shader inputs across the box. They cannot tie a
particular output spot to an input ray. In a separate PT experiment,
omitting both kinds of sky miss from the gather still left 41 pixels
over 0.10 in the 148,480-pixel test area. This leaves indirect light
in the cache and reflections to check.

**First 6 m trial in PT.** On this build the floor had 233 small
spots, 3,070 pixels above 0.05 and 552 above 0.10. The next pair had
3, 12 and 0. Mean display brightness in the box fell from 4.41 to
3.87 nits in five presents. The hair box in shot six measured 11.53 to
12.68 nits with 20.72% to 21.16% green in the first four presents.
This is one reproduction. Frame generation and cut timing differ from
the earlier take. Neither the floor nor the rare hair flash is closed.

**Final 24 m build.** With five native presents per shot and one
displayed frame per render requested, the first comparison had
297 small spots, 4,423 pixels above 0.05 and 632 above 0.10. The
next had 7, 37 and 0. The last two had none above 0.05. Mean floor
brightness fell from 4.50 to 3.81 nits. Use the same 1384 × 640 crop
as the sharing trial below. This confirms that the floor flash is
still present. Differences in capture settings and timing preclude
ranking the builds by these single takes.

**Door edge in RT.** Run `tools/chapter_tour.py inn FOLDER --check-edge`
on 32 consecutive native presents in each shot. On two runs of the
6 m candidate, the largest adjacent edge rises were 1.050× and
1.022×, within the 1.25× limit. In 743 and 724 ms the right panel
fell from 1.41 to 1.00 nits and 2.11 to 0.83. That drift is distinct
from the [earlier abrupt flash](recon.md#door-edge-flash-in-rt-2026-12-30).
All 192 frames in each film were readable. The first run hit the
documented rig fault at `exe+0xb5880c` during shutdown after recording.
The repeat closed normally.

On the 24 m build, the largest adjacent edge ratio was 0.999 over
32 presents. The right panel went from 1.62 to 0.96 nits in 748 ms.
The fixed hair box measured 11.60 to 12.28 nits with 20.15% to 20.61%
green over four presents. The capture completed and the game closed
normally. This leaves both intermittent flashes open.

**Sharing rays.** A private shader trial used four existing rays on
similar rough surfaces, evaluating the directions in each receiving
surface's frame. Use 128-pixel squares on the output and swap the two
sets on the second take. Omit the 6-pixel rim of each square. For the
1384 × 640 recording starting at (0,1328), use
`--box 24,32,1360,622 --squares 128 --distinct`.

| Treatment | Small spots | Pixels over 0.10 | First mean / fifth mean |
|---|---:|---:|---:|
| Even squares, sharing | 47 | 42 | 1.193 |
| Odd squares, control | 111 | 167 | 1.189 |
| Odd squares, sharing | 27 | 30 | 1.115 |
| Even squares, control | 92 | 153 | 1.085 |

The trial reduced bright points but repeated them 16 pixels apart.
Correlate the positive part of the first PQ difference with itself
shifted 16 output pixels horizontally and vertically. Keep both ends
inside the same set of squares, off the rims. The correlations with
sharing were 0.222 and 0.202, then 0.142 and 0.163. The controls gave
0.064 and 0.012, then 0.020 and −0.002. The first image still had more
light than the fifth. The initial 0.0.14 preview kept the original sampling.

### Tracking a flash to a ray in Kalm

In PT Performance, match the first two distinct images of shot five to
the samples entering the lighting buffers. The test build recorded
the position, direction, pre-exposed diffuse and reflected luminance,
hit distance and source for each path over 1.5 in either channel.
Map the centre of the input pixel to the output at twice the resolution.
Of 212 floor spots, 210 had a bright sample within 2.5 output pixels.
Shifting the list of spot positions by five offsets with wraparound
gave 8.5–12.7% matches by chance. The second frame's samples matched
15 spots at the original positions.

Within three pixels, take the brightest combined input at each maximum.
All 33 spots with peaks above 0.10 PQ had a match. In 23 the first
surface had no cached lighting and its own bounce reached the sky.
Eight reached the sky directly and two hit a surface with cached light.
For all 212 the corresponding counts were 42, 115 and 51,
with four other hits. This is a spatial match. RR combines inputs, so
a spot can have more than one cause.

Splitting the bounce on a cache miss into four rays for paths with high
specular weight brought the severe pixel count from 221 to 133 but left
more faint spots. Sharing eight directions in a small area left bright
patches. In a split recording their mean was 4.42 against 3.67 nits in
the control squares. Four directions with more space between them
still gave 4.72 against 4.27. Check mean light on both sides after
reconstruction even when integrated energy matches offline.

**Reflection-only trial.** In the first frame with a single ray per scenery pixel,
`kPathIndirectCut` assigns each of four lanes a pixel in a different
quadrant of a 32 × 32 input tile. The permutation within each 8 × 8
block changes with the frame. On a compatible plane each pixel evaluates
its own rough BRDF for the directions drawn by the others. For two
sampling densities p and q, exchange a quarter of the smaller density.
Unmatched samples retain their weight. The nearest allowed hit is six
times the separation. Occlusion from the receiving point is approximate.
Keep testing around thin obstacles. In this trial the diffuse estimator,
character pass and sharp reflections kept their own samples. See
[the wall test](#daylight-on-the-wall-in-kalm) for the later change
to diffuse light. The usual shader handles later frames and multi-ray presets.

`fit_seen_test --part player` compares the same one-ray wall facing
the sky, first alone and then with the shared directions. Across
9,360 rough pixels the reflected mean went from 3.0831 to 3.0862
and variance from 13.2598 to 4.0986. All diffuse values were identical.

Run the Chapter 2 opening in PT with six cuts and 12 presents per
cut. Use `--set y0=1328 --set y1=1968 --set x1=1384` and
`--ini FrameLimit/DynamicFG=2 --ini FrameLimit/GeneratedFrameWeight=0 --ini FrameLimit/Limit=0`.
Use `--set capture_test=17` to keep the original sampling on even squares,
33 to keep it on odd squares and 1 for the whole picture. Leave it
unset for the current sampler throughout. The following numbers
predate the diffuse change. Compare the two takes with
`chapter_tour.py specks FOLDER --cut 5 --box 24,32,1360,622 --squares 128 --distinct`.
The split columns exclude six pixels at each edge. Compare linear
mean nits across those same interiors. Mark a square set with no
interior pixels as `nan`.

| PT Performance, first two distinct images | Spots | Pixels over 0.05 PQ | Over 0.10 PQ | Peak rise | Nits at first / twelfth |
| --- | ---: | ---: | ---: | ---: | ---: |
| Even control | 104 | 1,272 | 163 | 0.159 | 4.708 / 3.918 |
| Odd candidate | 81 | 854 | 65 | 0.151 | 4.942 / 3.968 |
| Odd control, repeat | 115 | 1,528 | 158 | 0.175 | 4.368 / 3.689 |
| Even candidate, repeat | 73 | 731 | 40 | 0.152 | 4.488 / 3.778 |

Across the two comparisons, 321 severe pixels fell to 105. Above
0.05 the area fell from 2,800 to 1,585 pixels. At a 16-pixel offset
the positive differences on the candidate squares had horizontal
and vertical correlations 0.001 and −0.001, then 0.031 and 0.021.
There is still a brightness change. Candidate squares averaged
5.0% and 2.7% brighter in the first image and 1.3% and 2.4% in
the twelfth. Compare methods within each launch. Different regions
of the floor differ in their own light too. This is a partial improvement.

In a single six-frame RT Performance split with the control on even
squares, 97 spots fell to 77, 1,238 pixels above 0.05 to 836 and
175 above 0.10 to 32. Peak rise fell from 0.192 to 0.144. Mean
luminance was 4.50 against 4.81 nits at first, then 3.99 against 4.12
at the sixth. Repeat with sides reversed before estimating a typical RT gain.

**Full-screen PT.** With the candidate across the picture, the floor
had 177 and 182 small spots, 1,697 and 1,979 pixels above 0.05 and
144 and 151 above 0.10 across two launches. Both had zero above 0.10
at the next comparison. The first launch wrote all 36 presents and
hit the [character rig shutdown fault](../../docs/one-addon.md) at
`exe+0xb58879` on close. The session recovered its files. The second
wrote 30 presents and closed cleanly. The right wall around the
chapter title (3150, 64) to (3550, 895) still showed 583 and 329
severe pixels. Check that patch separately.

In RT with the same candidate and no split, the 32-frame door
check passed. The greatest rise at the jamb was 1.072× at frame two
against the 1.25× limit. The right panel still dimmed from 1.897 to
1.164 nits in 740 ms. The hair box was 16.16–16.40 nits over the first
four frames of shot six. This one sample cannot rule out a rare flash.
For these checks use `--set x0=2400 --set y0=64 --set y1=1144`
and `chapter_tour.py inn FOLDER --check-edge`. The right wall had
543 severe pixels on the first comparison and six on the next.

**Right wall.** A separate PT diagnostic recorded the incoming
diffuse and rough reflection paths before exchanging directions,
plus the lamp supplement from `PathAdded`. Use the same test and
distance as for the floor. In the first comparison, 66 of 67 spots
had a bright input within 2.5 pixels. Shifted matches ran from
4.5 to 9.0%. All 19 severe spots matched. In 13, the first surface
was sunlit static scenery 28.6–72.6 m away. Six of those paths also
reached the sky on the next bounce. For the other six severe spots,
three reached sky immediately and three at the second bounce.
No lamp supplement above the recording threshold was within three
pixels of a matched spot.

### Daylight on the wall in Kalm

**Which opening?** In shot five of the Chapter 2 opening, test
(3150, 64) to (3550, 895) at 3840 × 2160. Keep the title in the
spot counts. For mean wall light, omit it and the dresser. Use the
union of (3150, 64) to (3550, 220) and (3370, 480) to (3550, 895).

In one PT diagnostic, 31 of 32 severe spots matched a ray going
to the sky or more than 12 m. From one point on the wall trace
a 128 × 64 fan of directions towards the opposite wall, with and
without back-face culling. The same 58 directions got beyond 12 m.

In a second take, 61 of 62 spots had a bright input within 2.5 output
pixels. Shifting the list gave 1.6–6.5% matches. Choose the brightest
input within three pixels as in the floor test. Of 32 severe spots,
27 matched rays to scenery 27.8–115.8 m away and two matched sky.
All 29 kept their first distance at half precision or still missed
when traced again from their own origin with both sides of the
geometry included. The other three met surfaces 7.1–7.4 m away.

Scan the two walls straight through from inside on 256 × 128 grids,
with both sides and the scene's opacity tests. Project each recorded
ray to the plane of the window frames. Of the 29 long paths, 22
crossed the opposite wall and seven the side wall. Twenty-three
landed in open cells and six within 10 cm of one. The straight
scan and the oblique rays differ at the frames. This points to
undersampled daylight. It does not prove the room mesh is complete.

**Trial with shared diffuse light, rejected.** Restrict the exchange to the same
compatible rough pixels as the reflection pass. Consider a finite
hit beyond 12 m and 32 times the distance between ray origins.
Recast from each receiver to the hit, including both sides and
applying the geometry's opacity test. Require a front face within
1 mm of the original distance from that receiver to the point.
The direction in the BRDF is still the donor's. The angular
difference is under two degrees. Occlusion at the destination
is tested, but this is still an approximation for nonuniform
surfaces. Reflections retain the previous weights and visibility
approximation. There is no change to the character pass, direct
sky samples, local diffuse samples, or paths after the first frame.

For the diffuse part of a distant sample, sum the probability
densities for the original pixel and the receivers that can use it.
Each of these pixels gets the incident radiance times its own cosine
over π, divided by this sum. Where nobody else can see the hit, the
original pixel retains the entire sample. No limit on brightness.
This can add up to three visibility rays per eligible pixel at a cut.

`fit_seen_test --part player` puts a sheet 30 m off, visible
to just the upper half of the wall. The divider crosses one row of
sampling tiles. Stopping the visibility ray just short of the hit
changed two pixels below the divider. Checking the side of the hit
left all 4,680 lower pixels unchanged. Above it, 4,049 of 4,680
changed. Mean light went from 523.12 to 522.37 and variance from
1,089,918 to 330,103. The wall facing open sky still had zero diffuse
changes in that trial. Polished and character pixels matched exactly. Use
`RecordTrace` without a second `RecordBlend` to keep the probe
lighting and exposure fixed between pictures. Five polished pixels
had drifted when repeating the control with two blends.

**Split setup.** Use the Chapter 2 PT opening settings
above with six cuts, five presents each and
`--set x0=3104 --set y0=32 --set x1=3600 --set y1=928`.
In the trial, `--set capture_test=24` leaves the previous
reflection-only exchange on even squares, 40 on odd squares and
8 everywhere. Leaving it unset enabled sharing throughout.
Use `chapter_tour.py specks FOLDER --cut 5 --box 46,32,446,863 --squares 128 --distinct`.
The last four columns count all pixels over 0.05 and report peak
rise × 1,000 in each set. Compare the first two distinct frames.

| PT Performance | Spots | Pixels over 0.05 | Over 0.10 | Peak PQ | Wall nits at first / fifth |
| --- | ---: | ---: | ---: | ---: | ---: |
| Previous, even | 30 | 666 | 209 | 0.291 | 3.262 / 2.950 |
| Updated, odd | 26 | 539 | 160 | 0.242 | 3.390 / 3.107 |
| Previous, odd on repeat | 36 | 734 | 204 | 0.280 | 3.005 / 2.507 |
| Updated, even on repeat | 27 | 541 | 189 | 0.206 | 2.854 / 2.470 |

Across both takes the severe count fell from 413 to 349 and area
above 0.05 from 1,400 to 1,080. The updated squares averaged
9.1% and 15.5% more light in the first picture than the fifth,
against 10.6% and 19.9% on the previous method. One spot near
(3462, 758) lasted two frames on the repeat. Comparing the first
and third instead, the severe totals were 506 and 423. The sample
is small and the gains vary. The shot still flashes.

Without checking visibility, the earlier trial gave only 130
severe pixels against 384 but could transfer light through a
divider. With a fixed quarter per neighbor and a visibility check,
one split lost 21 severe pixels but gained 71 above 0.05. The repeat
lost 413 severe pixels. The two promising splits did not hold in the repeat below.

**Wider group, repeat tests.** The same method using a vector instead of an
indexed array ran two more PT splits including the floor. The update had 157 severe
wall pixels against 145 in the first split, then 237 against 149.
Together with the first two takes, the count rose from 707 to 743
despite reducing area above 0.05 from 2,381 to 2,112. On the floor
the two wider recordings gave 69 against 112. A single full PT frame
had 320 severe pixels on the wall and 189 on the floor. All 30
presents were saved before the known shutdown fault at
`exe+0xb5880c`. The session restored the files and both repeats
closed normally. In the RT recording the door edge peaked at 1.132×
within the limit but 487 severe pixels remained on the wall. Do not use this version.

**Which rays could move?** In a diagnostic take, record the
retained weight and each candidate receiver's visibility result.
Of 385 bright samples beyond 12 m, 248 had at least one receiver.
Of 19 severe spots, 15 were near bright original samples. Three
of those were sky, three were nearer surfaces and nine reached
distant surfaces. Only one of those nine shared its sample.
Of 27 potential receivers, five failed the surface checks, six
met a back face and 13 hit something else at least 5 cm before
the destination. All three successful links belonged to one ray.
After exchange a bright spot can also come from a neighboring
pixel. This test counts matches to the original sources only.

**Closer neighbors.** Looking for diffuse samples in the same
8 × 8 block improved the severe count from 503 to 206 on one split.
On the other split it rose from 142 to 158 and a bright spot
persisted into the second frame. Against the third frame, 151
severe pixels became 272 in that take. Do not use this version.

### Two more directions at the cut

**All rough scenery, rejected for cost.** Keep the earlier rough
reflection exchange. For diffuse light, use
the original joint ray, with its original weight, and two cosine
samples from `SectorRay` at the **same pixel**. Average the three.
Only rough scenery in the first frame of the one-ray path takes the
extra samples. The pixel's ordinary test for moving geometry still
applies. Leave characters, polished surfaces, multi-ray presets and
subsequent frames alone. No new history or brightness limit.

Use the [PT wall test](#daylight-on-the-wall-in-kalm) crop and split
settings above. In the one-ray path, `capture_test=8` disables the
two extra samples and keeps the reflection exchange, 24 does so on
even squares and 40 on odd squares. Bit 1 disables both changes at
a cut. These controls apply to capture tests only.

| PT Performance | Spots | Pixels over 0.05 | Over 0.10 | Peak PQ | Wall nits at first / fifth |
| --- | ---: | ---: | ---: | ---: | ---: |
| One ray, even | 25 | 575 | 204 | 0.294 | 2.652 / 2.447 |
| Three rays, odd | 30 | 510 | 113 | 0.201 | 3.206 / 2.882 |
| One ray, odd on repeat | 43 | 790 | 214 | 0.244 | 3.121 / 2.905 |
| Three rays, even on repeat | 22 | 392 | 87 | 0.153 | 3.199 / 2.991 |

The area over 0.10 PQ fell from 418 to 200 and over 0.05 from
1,365 to 902. Comparing first and third instead of first and
second gave 463 and 233 severe pixels. Light still settles.
On the updated squares mean wall luminance started 11.3% and
6.9% above the fifth frame. On the previous method it was
8.4% and 7.4% above. More faint spots appeared in one split.

In `fit_seen_test --part player`, put a sunlit sheet 30 m away above
a divider with no light from the sky. Raise the number of diffuse
rays without blending the probes again. The mean went from 522.51
to 515.00 and variance from 1,090,351 to 322,743. No diffuse value
changed below the divider or on the character or polished strips.
Use bits 1 and 8, one diffuse ray in both, for the separate test
of the rough reflection against the sky.

### Sampling daylight through openings

The GPU timestamps for the scenery lighting pass in shot five were
5.51 ms with one diffuse ray and 16.72 ms with three. In the first
wall diagnostic all 32 severe spots matched surfaces with roughness
0.68–0.76. Restrict the extra samples to surfaces where `BroadLobe`
has reached 1 (roughness at least 0.62). This brought the pass to
12.17 ms. Testing for an opening before lighting the hit brought
it to 7.76 ms. These are separate PT runs at 1920 × 1080 internal
resolution. The full frame includes other passes.

Keep the rough reflection work from the previous preview. For
diffuse light on the first frame of a one-ray shot, split the integral
by the first hit distance. Classify the original ray **before** the
reflection pass changes its hit distance. Through 12 m, keep the
original weighted result. Beyond 12 m, including the sky, take the
mean of three estimates. The first is the original weighted ray
if distant, zero otherwise. For each of the other two, sample a
different half of the cosine distribution at the same pixel.
`FirstHopOpen` tests the masks and geometry out to 12 m. A blocked
direction contributes zero. An open direction takes the full lighting
path. Always divide by three, even if only one direction reaches
daylight. The distance only changes the allocation of samples.

Limit the extra work to fully rough lobes when the eye has raised
the daylight (`EyeAdjusted() > 1`). The inn reached 8. Characters,
polished surfaces, ordinary frames and higher ray counts retain
their original sampling. This uses the same split controls as the
all-rough test above.

**GPU fixture.** Set the eye to 8 and one material strip to roughness
184/255. In the 30 m test 1,997 of 2,376 upper pixels changed and
none below the divider. Mean light went from 559.08 to 554.99 and
variance from 1,345,912 to 394,446. All smoother and character
pixels matched exactly. This test runs last so its additional probe
updates cannot affect the earlier single-sided wall measurement.
With a sheet 30 cm from the wall under a grazing sun, 4,745 of
4,752 pixels were lit. Nine changed. A ray
almost parallel to the sheet can travel over 12 m before hitting it.

**Cost at the cut.** In a separate timed pair with the eye test,
use the same add-on with bit 8 on and off and record the wall crop.
Log the GPU timestamp pair for `kGiSample` and mark the frame at
`since_cut == 0`. The two counters have different origins. Align
the six cut markers with the pass peaks by maximizing the sum of
durations at the six markers for a single offset. The next best
sum was 16.63 versus 30.82 ms in the control and 17.46 versus
39.24 ms in the trial. For the whole frame use PresentMon's
nearest present by QPC, within 0.5 ms in shot five.

| PT Performance | Previous | Extra distant samples |
| --- | ---: | ---: |
| Shot five, scenery pass at cut | 4.91 ms | 7.46 ms |
| Same pass on next frame | 2.52 ms | 2.52 ms |
| GPU busy for the whole frame | 41.75 ms | 46.66 ms |
| Interval between presents at cut | 42.99 ms | 34.29 ms |
| Mean GPU busy, two frames before through five after | 25.93 ms | 26.76 ms |
| Wall pixels over 0.10, first against second | 450 | 170 |
| Same, first against third | 485 | 223 |
| Wall nits, first / fifth | 2.04 / 1.82 | 2.40 / 2.10 |

These two launches include capture, timing and logging. They cannot
establish a frame rate improvement. The pass alone exceeded the
0.5 ms budget at this cut. The wall still had bright spots and the
first frame was 12.2% and 14.2% above the fifth respectively. The
cut shader compiled to 117.6 KiB of DXIL with no double precision
or local array storage. The ordinary pass was 117.5 KiB.

**PT split repeat.** Use the same chapter and controls as above,
this time capturing `--set x1=3552 --set y0=32 --set y1=1952` at
4K. Use `chapter_tour.py specks FOLDER --cut 5 --squares 128 --distinct`
with `--box 3150,32,3550,863` on the wall and
`--box 24,1328,1360,1918` on the floor. Swap even and odd squares
on the second launch. These are first against second distinct image.
The final column compares the mean of each set in the first image
with the same pixels in the fifth.

| Surface and take | Method | Spots | Pixels over 0.05 | Over 0.10 | Peak PQ | Initial excess |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Wall A | Previous | 29 | 760 | 274 | 0.258 | 8.0% |
| Wall A | Updated | 34 | 560 | 130 | 0.155 | 4.7% |
| Wall B | Previous | 34 | 554 | 138 | 0.180 | 8.5% |
| Wall B | Updated | 27 | 359 | 78 | 0.196 | 11.8% |
| Floor A | Previous | 47 | 457 | 28 | 0.212 | 18.5% |
| Floor A | Updated | 41 | 315 | 4 | 0.103 | 19.1% |
| Floor B | Previous | 90 | 1,348 | 167 | 0.186 | 18.7% |
| Floor B | Updated | 100 | 1,242 | 92 | 0.134 | 18.3% |

The severe area fell in both takes on both surfaces, from 412 to
208 pixels on the wall and 195 to 96 on the floor in total. Against
the third image these went from 466 to 230 and 229 to 135. Wall
peaks over 0.10 fell from 24 to 17. The highest peak in B rose.
Including fainter peaks, the totals barely changed (63 to 61 on
the wall, 137 to 141 on the floor). The area on the floor over 0.05
against the third image even rose from 2,503 to 2,522. This
reduces the severity of the flashes. The brightness change across
the cut remains outside the 5% goal.

**Full PT check.** Across six unsplit shots at 4K, the fifth
shot gave 143 severe pixels on the title wall (329 in the previous
recording) and 94 on the floor (151 previously). The wall started
10.2% brighter than its fifth picture, the floor 10.7%. Inspect
the wood by the window as well. On the third cut the first pair
had 81,689 pixels above 0.05 across the frame, up from 6,385 in a
different launch. The largest connected patch was on the paneling
at (643, 817), covering 24,033 pixels. This large patch did not
repeat in the two PT splits. Those gave 467 against 1,204 moderate
or higher pixels, then 1,513 against 262 (previous against updated
over the recorded area). The strongest dot in the unsplit third shot
was by the boot. Counts from moving shots include motion.

**Post beside the left curtain.** In the fifth shot the largest
patch was on the left (x 7–127, y 296–745). Compare the strip
(40, 320) to (92, 710) just beside the red curtain. It fell from
39.23 nits to 12.85 in one frame, then 12.15 by the fifth.
The earlier recording gave 53.32, 13.89 and 11.56. In A the
first frame was 3.91 times the fifth on the old squares and 4.82
times on the new. In B the ratios were 3.89 and 4.41. Both
methods showed a broad change. See [the material trace](#first-light-on-the-post-in-kalm)
below. A test counting only disappearing dots can overlook it.

**RT Performance.** The 32-frame unsplit 4K crop (2400, 64)
to (3840, 1144) passed the jamb check with a peak ratio of 1.059
at frame ten. The right panel went from 1.203 to 1.030 nits.
The title wall fell from 2.824 to 2.090 nits. Its first frame
had 256 severe pixels, against 543 in an earlier recording with
different adaptation. The fixed hair box on shot six changed
from 11.74 to 12.70 nits in four images with green share
20.6–20.8%. The hair blurs at the second frame. These checks
alone do not establish that the intermittent hair flash is gone.

Use 32 presents and a crop of (3104, 32) to (3840, 928) with
`capture_test=24`, then the full picture with five presents and
`capture_test=40`. The severe counts on the wall were 218 against
167 in A and 192 against 12 in B (previous against updated).
The first-to-fifth excess was 11.4% against 9.5% and 7.2% against
3.0%. By frame 32 of A this had reached 37.1% and 24.2%. Both
methods show substantial dimming. In B the floor had 28 against
27 severe pixels and 15.4% against 15.1% excess. The post and
curtain still had a broad change in RT.

### First light on the post in Kalm

Use the fifth cut of the Chapter 2 opening at 3840 × 2160 HDR,
1920 × 1080 internal resolution, Performance, generated frames off.
The narrow strip immediately left of the curtain is (40, 320)
to (92, 710). Keep frames 1, 2 and 5. Inspect the floor separately.

```text
python tools/chapter_tour.py specks FOLDER --cut 5 --distinct --patches --box 40,320,92,710
python tools/chapter_tour.py specks FOLDER --cut 5 --distinct --patches --box 24,1360,1360,1950
python tools/chapter_tour.py specks FOLDER --cut 5 --distinct --patches
```

**Which surface changed.** The post contributed 5,070 internal
pixels on each of the first two frames. Mean linear base colour
was (0.074, 0.046, 0.028), roughness 0.757 and camera distance
11.04 m. Direct lamp and sun contributions were negligible.
Pre-exposure stayed at 1/128. The change was visible in both
diffuse and glossy light before Ray Reconstruction.

In a second PT recording, the post went from 52.52 nits to
19.92, then 14.66 by frame five. Trace the first hit of each
scenery sample in `GatherRaySharcFast`. Record instance plus geometry,
material record, position, albedo, whether light came from the
cache, incoming radiance and the diffuse weight. At frame one,
2,198 environment hits had no material record yet. These accounted
for 92.1% of the weighted incoming light. Just two meshes supplied
89.0%. Both used linear grey 0.35. On frame two their measured
albedos averaged 0.052 and 0.161 in luminance. The light cache
filled too. After changing only when materials were sampled, the
first picture still drew 71% of the light from hits that had to
trace their own lighting, but the large flash was gone.

**Order of passes.** In PT the composite could only teach the
environment a colour after the first bounce was complete. In RT
the earlier draws can sample materials, but the first bounce
still saw missing colours. Keep the base colour from the light
draws in both modes. At a cut, after judging whether the scene
fits and before tracing indirect light, sample one pixel per
8 × 8 block. Check the view, frame, bound heap and scene verdict.
Trace near raster depth, with the usual cutout test. Learn visible
environment colours with the same base colour and metallic rule
as the composite. Existing tiles and character or prop sections
keep their records. A mesh outside the picture can still lack a
colour. No persistent lighting history or exposure correction was
added.

**Offline checks.** The player test covers a diffuse wall, a
metal wall, an unrelated view, a tile and a section. In the
RenderDoc material replays, remove all tiles and any previously
learned colours before one dispatch. Trace the visible pixels
again immediately. Require at least 95% coverage and a lower
median error than grey. The error is the largest absolute
channel difference against the G-buffer, in linear light.

```text
python RayTracing/tools/rdc/replay_capture_set.py captures/guided-rt --only kalm.albedo street.albedo ship.albedo
```

| Replay | Pixels with colour / environment pixels | Median error | Grey |
| --- | ---: | ---: | ---: |
| Kalm | 1,460,602 / 1,460,605 | 0.0258 | 0.3216 |
| Ship | 924,809 / 925,443 | 0.0098 | 0.3332 |
| Street | 1,767,010 / 1,767,873 | 0.0414 | 0.2431 |

All three passed GPU validation. Kalm event 11363 binds G-buffer
C as sRGB texture 2320 at t5. Include the other geometry groups
from the replay script. With the first batch alone the material
test missed geometry and failed its colour checks. On Kalm,
25 timed dispatches with the records emptied each time and GPU
validation off took 0.104 ms at the median and 0.110 ms at the
95th percentile. These timestamps cover the new dispatch alone
at 1920 × 1080. The earlier cost of the daylight rays remains.

**In game.** Compare separate full-frame launches of the wall
preview and the early sampling build. For each pair verify that
`opening_request.json` differs only in `addon_sha256`. The
previous RT daylight split had `capture_test=40`. Use a fresh
unsplit control for RT. A pixel counts when its
first-frame luminance exceeds the brightest neighbour within
12 pixels on the next distinct frame by more than 0.05 PQ.
The severe threshold is 0.10. Report the largest connected area
including diagonal neighbours. Running inside a box restricts
the neighbourhood to that box.

| Post strip | Nits on frames 1, 2, 5 | Pixels | Severe | Largest area |
| --- | --- | ---: | ---: | ---: |
| Previous PT | 39.23, 12.85, 12.15 | 16,334 | 298 | 15,904 |
| Early PT | 12.78, 11.68, 10.76 | 0 | 0 | 0 |
| Previous RT | 43.85, 18.86, 13.39 | 7,731 | 26 | 5,770 |
| Early RT | 10.88, 9.78, 8.90 | 12 | 0 | 12 |

Across shot five the largest fading patch went from 24,404
pixels to 72 in PT and from 8,199 to 94 in RT. The biggest
changes in shot six followed the moving edge of the sword.
The first frame of the post still exceeded the fifth by 18.8%
in PT and 22.2% in RT.

Repeat each mode in a new process. Keep (0, 96) to (1376, 1968)
for eight presents per shot. Again there were no severe pixels on
the post, with ten above 0.05 PQ in PT and four in RT. The PT
post went from 9.01 nits to 6.80 to 5.86 on frames 1, 2 and 5.
RT gave 11.02, 10.13 and 9.84. Frame eight gave 5.94 and 10.03.
The PT repeat started 53.8% above frame five, RT 12.0%. The
5% settling goal remains open. See [the first cache update](#averaging-the-first-material-samples-in-kalm)
for the next set of comparisons.

Floor excess went from 10.7% to 5.3% in PT and 12.9% to 7.6%
in RT. Severe floor pixels went from 94 to 107 and 68 to 152
respectively. On repeat the same build gave 6.7% and 197 severe
pixels in PT, 3.4% and 55 in RT. The title wall held 113 severe
pixels before and 95 after in PT, 313 and 223 in RT. The runs
start with different ray samples. The improvement to the broad
flash on the post is repeatable. The effect on individual dots
remains uncertain.

### Averaging the first material samples in Kalm

Use the same shot, strip and HDR measurement as [First light on
the post](#first-light-on-the-post-in-kalm). To separate the
lighting cache from the material at the hit, follow the first
scenery ray at each of the 5,070 internal pixels for nine frames.
Record its material, diffuse weight and incoming light. At static
hits also trace the sun from the actual point and from the cell's
current point, using the same lifted origin and static mask as the
update. Compare the two only for newly lit cells. Older cells
contain a mean of previous samples.

**What changed.** In one PT run, 2,380 hits on the second frame used
newly lit cells. Among those, 187 sunlit hits shared a cell
whose point was in shadow and 77 shadowed hits shared a cell
whose point was in the sun. The errors partly
cancelled. Mean weighted incoming light rose from 1.05 to 1.17
in pre-exposed units while the displayed strip went from 12.32
to 11.40 nits. Raw incoming light alone cannot predict the picture.

In a separate diagnostic run, force the first static hits in the
upper left to trace their own lighting. Keep the usual lookup for
the next bounce. No first hit in the strip used the cache in any
of the nine frames. The post still started 14.9% above frame
five, against 17.0% in the first run. One surface that supplied
sunlight to the post used a single learned colour. Its luminance
started at 0.190 in the first run, 0.156 in the second and 0.090
in a third. It had no tile during those nine frames.

The third run tried initializing a new cell with the mean
sunlight already traced at its hits. In the 256-frame Kalm PT
replay that changed mean brightness by −0.09% and noise by less
than 1%. In game the post started 14.2% *below* frame five.
The material estimate rose from 0.090 to 0.131. This experiment
alone did not fix the cut. The runs use independent ray samples.

**Material sampling.** In the old cut pass, several pixels could
read the same record. Only one won the compare-exchange. Each
later winner got an eighth of the result regardless of how many
samples came before. Use three dispatches at a cut. Clear a sum
and count per mesh, collect every valid 8 × 8 grid sample in
linear light, then write one mean per visible untiled mesh.
The RGB sums use units of 1/1023 so that even a 16384 × 16384
white surface fits in 32 bits per channel. The sums reuse the
buffer for scene colour rows, with a UAV barrier after each
dispatch. Allocate the larger of the row data and 16 bytes per
record (16 MiB for the game's record capacity). The scene fit
test, alpha test, metallic response and ordinary sampling
between cuts are unchanged. No extra shadow
ray, brightness correction or frame history is involved.

`fit_seen_test --part player` gives one mesh a striped material,
checks the mean against the same grid on the CPU, changes the
material on the next cut and repeats with different initial
records. A mismatched view keeps the previous result.

**First sunlight in a cell.** A static hit with no cached light
already traces a shadow ray. At each of those hits, accumulate
the cosine towards the sun if visible and zero otherwise. Count
all of them. Before the first update the first two words of
`BounceWatch` are unused. Store the sum in units of 1/4096 and
the count there. Clear both with the light on initial allocation,
eviction, expiry and invalidation. After the dispatch barrier,
use their mean for the cell's first direct sunlight. Use the
ordinary ray if there is only one sample, the sum or count could
be invalid, the cell wasn't asked for last frame or a shot change
reset the lighting. Lamps, further bounces and updates after
the first keep their own rays. This adds no per-cell storage.

On the third diagnostic recording, 3,139 rays in the strip
used newly lit cells on frame two. Compare each ray with the
direct sunlight traced at its own hit, after multiplying by its
material and diffuse weight. Using the cell point alone gave a
root mean square difference of 5.56. The returned light with
the new estimate gave 4.08, including light from other sources.
Mean absolute difference went from 1.37 to 1.42. This is a
trade-off. The average reduces extreme errors but can still give
some sunlight to a shadowed hit within the cell.

In the player test, put six new cells in direct sun with
100 nits available and no other light. Check 50 for the mixed
cell and zero for the cell whose samples all missed the sun.
Stale, single, impossible and overflow counts must leave the
ordinary 100-nit ray intact. On the next update the first two
cells must reach 75 and 50.

**Matched game captures.** Compare the early sampling preview
with both changes in place. Match the Chapter 2 save and every
field of `opening_request.json` except the add-on hash, including
the capture rectangle for each pair. On the repeats, subtract
96 from both y coordinates in the `--box` examples above. With
`--distinct --patches` the tool reports the first and the worst
signed departure in mean nits from frame five. Present indices
in the tool are zero-based, including duplicates. The table
counts distinct pictures from one.

| Post strip | Previous first vs fifth | New nits on frames 1, 2, 3, 4, 5 | First vs fifth | Largest departure |
| --- | ---: | --- | ---: | ---: |
| PT | +18.8% | 9.75, 9.00, 8.91, 9.20, 10.01 | −2.6% | −10.9% on 3 |
| PT repeat | +53.8% | 11.76, 11.47, 11.24, 10.85, 10.52 | +11.8% | +11.8% on 1 |
| RT | +22.2% | 12.21, 11.80, 11.54, 11.57, 11.53 | +5.9% | +5.9% on 1 |
| RT repeat | +12.0% | 13.90, 12.55, 12.15, 12.05, 11.82 | +17.6% | +17.6% on 1 |

The mean absolute first-frame difference fell from 26.7% to 9.5%.
No run held all five frames within 5%. The repeats continued to
dim, to 10.07 and 11.24 nits on frame eight. Both builds had
zero severe disappearing pixels on the post. A preliminary PT
run with material means alone started 40.6% above frame five.
The short runs do not establish the gain from each change alone.

| Region | Runs | Mean absolute first vs fifth, previous → new | Severe pixels, previous → new |
| --- | ---: | ---: | ---: |
| Post | 4 | 26.7% → 9.5% | 0 → 0 |
| Floor | 4 | 5.7% → 3.4% | 511 → 321 |
| Post and curtain | 4 | 7.3% → 5.0% | 320 → 397 |
| Title wall | 2 | 6.3% → 11.0% | 318 → 200 |

Severe counts sum the first-to-second comparisons over the
listed runs. The wider left box spans (0, 132) to (440, 910).
For the title wall use the earlier two strips, the top
(3150, 64) to (3550, 220) and the side (3370, 480) to
(3550, 895). Find neighbours within their enclosing box.
Across all of shot five, severe pixels went from 1,310 to
1,263 in PT and stayed at 1,619 in RT. The largest fading patch
went from 72 to 122 pixels in PT and from 94 to 89 in RT. The
broader flash is still absent. Isolated bright dots and the wall
drift remain open.

**RenderDoc material replays.** Use the same three recordings
and the same missing-tile test as above. All three passed GPU
validation with unchanged coverage. Median maximum channel
error in linear light fell from 0.0258 to 0.0147 in Kalm,
0.0098 to 0.0080 on the ship and 0.0414 to 0.0397 on the street.

**GPU time.** On the same Kalm replay, time 25 complete cut
passes with empty material records and validation disabled at
1920 × 1080. Median cost rose from 0.104 to 0.151 ms, the
95th percentile from 0.110 to 0.160 ms. The slowest new sample
took 0.388 ms. The three dispatches run only on arrival. For
ordinary PT frames, use `time_variants.py` to switch the bounce
cache, base and character shaders back to the previous code on
the same replay. Those lighting passes took 3.586 ms with the
change and 3.590 ms without, within the reported ±0.020 ms.
The timestamps cover only the measured passes.

### Glare at the Kalm cut

**Where the dots enter.** The final HDR pixel shader combines two
pictures. It takes the scene from Ray Reconstruction (RR) and adds
a separate glare texture. A bright sample can disappear from the
scene and still reach the display through glare.

In RenderDoc frame 33127, event 11821 starts `GlareReductionPS`,
12067 finishes `GlareCompositionPS` and 12082 samples
`ColorTexture` at t1 and `GlareTexture` at t2. The recording
uses a single output and a different resolution path. Check the
live bindings too. In the modded Chapter 2 opening the 3840 × 2160
scene is the RR output. The first 1920 × 1080 glare draw reads
another resource. Its chain's last target is the final draw's t2.
The live three-output shader (DXIL hash
`715ac457e6ec1aad244942db1f191854`) also reads
`GlareContext.xy` from its globals at byte 784. At (1, 0.928)
the blend before tone mapping is 0.928 times the vignetted
scene plus glare. Switching the weight off also changes the
coefficient on the scene.

**Frame matching.** Use the fifth cut, Performance at 1920 × 1080,
HDR10 at 3840 × 2160. Record the selected `eval.pInColor`, the
output immediately after `NGX_D3D12_EVALUATE_DLSSD_EXT` and
the same region after the mod's motion blur. For the glare
draws, copy the render target immediately after each draw at
1920 × 1080. Wait for the recording's GPU completion marker
before reading. Match the evaluation number to the capture's
present counter and the actual resources bound for the final
draw. Check the game and RR history resets on frame one only,
pre-exposure 1/128 throughout and no missing or repeated frames.
In the original PT and RT runs the RGB values after blur matched
RR in all three crops on all nine frames.

**Original glare.** Count the pixels on frame one more than
0.10 PQ brighter than everything within 12 pixels on each axis
in frame two. Use the two wall strips and the larger left box
above, with the same neighbours inside each enclosing rectangle.
At each of those coordinates compare the linear luminance at
each stage against twice its own next-frame neighbourhood peak.
Sample half-resolution textures bilinearly at display pixel
centres. This second test uses a ratio, independent of the
absolute units of each stage.

| PT run | Region | Severe HDR pixels | First expansion above 2× | Final glare above 2× | RR above 2× |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | Title wall | 197 | 197 | 197 | 0 |
| 1 | Left | 47 | 47 | 47 | 0 |
| 2 | Title wall | 95 | 95 | 95 | 0 |
| 2 | Left | 77 | 77 | 77 | 0 |

At (3370, 625) in the first run the screen fell from 34.66
to 1.55 nits. RR went from 0.0241 to 0.0226 and glare from
0.1056 to 0.0018. The largest drops in the left box were on
the bench under the window. That box includes more than fabric.

**Spatial control.** On the same shot, keep the original final
draw and coefficients. After the last glare composition and
before the game samples it, use `CopyTextureRegion` to zero
alternate 32 × 32 squares in the glare map. Leave squares with
odd x-tile plus y-tile parity untouched. Compare readbacks
before and after. All 2,119,680 checked texels per mode over
six frames were either identical or zero as requested. Each
square covers 64 × 64 display pixels. Exclude a two-pixel rim
for bilinear filtering. Keep the same neighbourhood rule as
above for the HDR test.

| Mode and region | Severe pixels with glare | Severe pixels in cleared squares |
| --- | ---: | ---: |
| PT wall | 48 | 0 |
| PT left | 27 | 0 |
| RT wall | 65 | 0 |
| RT left | 78 | 0 |

That is 218 of 421,440 pixels versus 0 of 423,832. Before
clearing, the two groups had 8,033 and 7,835 pixels above the
2× glare criterion. Excluding a 14-pixel rim so the entire
neighbourhood stays on the same side gives 103 of 150,912
versus 0 of 151,648. Counts are pixels, including neighbours
in a spot, rather than independent events.

**Brightness changes.** Removing glare also removes real light around
the window. In the fabric strip (136, 166) to (208, 432) the
cleared parts still started 11.5% below frame five in PT and
7.7% below it in RT. These are fixed screen regions with
different surfaces in the two sets of squares. The control
isolates the disappearing spots. It does not separate the
causes of the slower changes in regional means.

Two diagnostic methods were excluded. Extra final draws
returned black. A bulk rectangle clear terminated a test
session in the graphics driver. Only the texture-copy runs
contribute to the spatial control. No test code is in the
preview.

### Using reconstructed light for glare

**The live source.** At Performance in the 4K Chapter 2 opening,
`AntiFlickerPS` writes a 960 × 540 R11G11B10 texture before
Ray Reconstruction (RR). On the first frame of shot five, its
only texture was `ColorTexture`, the same 1920 × 1080 RGBA16F
resource as RR's colour input. On frame two another variant read
depth, velocity and the previous 960 × 540 target as history.
It wrote a second such target. Each frame's target was t0 of
`GlareExpansionPS`. The first frame therefore sent unreconstructed
light into glare through a draw with no history. The alternating
resources are the game's. We leave them alone.

| Live RT draw | DXIL hash |
| --- | --- |
| AntiFlickerPS, first frame | `54983a748575d5b35fad4f02ec8a2f8a` |
| AntiFlickerPS, with history | `e4e30dbe217fb8c92b8cc30afab63c13` |
| GlareExpansionPS | `4d4a222bb86987b1eef84ff412ce3cd7` |
| GlareReductionPS, next draw | `fc368352006f89194bd128f61d1fa41f` |

**What changes.** After a successful RR evaluation and any motion
blur, `reconstruction/glare.hlsl` averages 4 × 4 display pixels
in linear light per source texel. Four bilinear samples suffice.
For this twofold expansion, the game repeats each texel over a
2 × 2 block in the 1920 × 1080 target. Use the same footprint,
64512 clamp and `PrecisionModulator` (0.072 here). At the expansion
draw, copy the result into its target. Leave reduction, composition,
lens effects and the final scene mix to the game.

This path requires traced GI, a whole packed RR picture, a matching
expansion in the last eight presents and a full target with the
same dimensions and scale in this present. Check the reflected
constant offsets, both viewport origins, source size and destination
**inverse** size, the fields the expansion shader actually reads.
The unused forward size had unrelated values. The first observation,
a changed scale or size, missed evaluations and unsupported layouts
use the original draw. Each result goes to one draw at most.
We remember the layout and multiplier between frames.

**Read both on one frame.** In a diagnostic build, issue the original
draw and copy the result to readback. Apply the replacement and
copy that too. Record RR after blur, and the composed glare as
above. Match all six frames to the evaluation and present. Both
runs reset on the first frame alone at pre-exposure 1/128. The
regions below are display boxes divided by two, without any masks.
At each half-resolution texel count a first-frame luminance over
twice the brightest in a 13 × 13 neighbourhood on frame two.

| Mode | Display box | Original expansion | Replacement | Composed with replacement |
| --- | --- | ---: | ---: | ---: |
| PT | (0, 96)–(480, 960) | 1,908 | 4 | 0 |
| PT | (3104, 32)–(3584, 928) | 3,120 | 0 | 0 |
| PT | (64, 1392)–(1248, 1872) | 3,564 | 0 | 0 |
| RT | (0, 96)–(480, 960) | 1,736 | 4 | 0 |
| RT | (3104, 32)–(3584, 928) | 3,028 | 0 | 0 |
| RT | (64, 1392)–(1248, 1872) | 3,240 | 0 | 0 |

Recompute each channel from the corresponding sixteen RR pixels
and the recorded multiplier. In 2,119,680 texels per mode the
maximum error was 1.012 steps or less in the destination format.
The eight remaining input texels also passed the 2× test in this
independent calculation.

**Cost and fallback.** `motion_blur_test --gbv` checks an impulse
in each of two corners, a constant field, partial thread groups,
an unchanged source, missed pictures, scale changes, repeated draws
and a subrectangle. `motion_blur_test --time` measured 0.030 ms
median for the 4K dispatch and copy together over 15 warm runs
on the test GPU. This measures the replacement in isolation.
The game also saves the cost of the original expansion draw.

**Display check.** Compare uninstrumented builds in separate
launches of the same opening, five distinct HDR frames per cut,
frame generation off. Use the 0.10 PQ test above on the first
two frames. The floor here is (100, 1420) to (1220, 1832).
Counts come from the display image and include neighbouring
pixels in the same spot.

| Mode | Wall, before → after | Left, before → after | Floor, before → after |
| --- | ---: | ---: | ---: |
| PT | 71 → 0 | 68 → 0 | 37 → 0 |
| RT | 129 → 0 | 138 → 2 | 60 → 0 |

The remaining pair at (2, 324) and (3, 324) is on wood at the
edge of the screen. The next three transitions had one severe
pixel in PT at (276, 304), on the bright window divider, and
zero in RT across those regions. In earlier trials of the same
filter the first transition had zero in both modes. Two on the
divider in RT crossed the threshold on the second transition.

Lamp and window checks, frame five in nits. For the shade use
shot three (1704, 21) to (2042, 88), for the wall beside it
shot four (662, 376) to (866, 557), and for the sill shot five
(274, 440) to (424, 541).

| Mode | Lampshade | Wall by lamp | Windowsill |
| --- | ---: | ---: | ---: |
| PT | 325.6 → 324.5 | 288.5 → 289.3 | 199.7 → 201.8 |
| RT | 324.6 → 325.7 | 288.1 → 287.5 | 187.2 → 203.3 |

**Moving past the window.** In PT Performance, load `kalm_inn.sav`.
Start near heading −9° and pitch 5°, pan to −20° and back.
Capture 84 half-resolution HDR frames every second present on
each leg. Track the lamp and window separately. Restrict the
window search to one row of panes. Pair moving frames on the
same leg by screen position, then register the two crops by
normalized correlation. One camera was about 0.7° higher. Both
subjects had 46 pairs, correlation at least 0.97 after registration.

| Patch | Previous median nits | New median nits | Median absolute change per pair |
| --- | ---: | ---: | ---: |
| Lampshade | 351.46 | 352.70 | 0.31% |
| Wall beside lamp | 180.52 | 180.63 | 0.23% |
| Glass | 286.32 | 281.53 | 2.13% |
| Dark vertical divider | 1.68 | 1.95 | 16.78% |

The shade and glass stayed bright. The increase on the divider
was small in nits and large relative to its starting value.
Separate camera paths cannot isolate how much comes from glare.

**Mean brightness can still change.** Relative to frame five, the
wall started 2.7% darker in PT and 0.5% brighter in RT. The sill
started 11.8% and 9.2% darker. The curtain strip started 5.5%
darker in PT and 5.5% brighter in RT, and an earlier PT trial
started 17.9% darker. Separate launches vary. Keep the broader
brightness change as a separate test of lighting and reconstruction.

### Brightness after the cut to the Kalm window

The sill brightens over several frames after a cut even with
the [glare correction](#using-reconstructed-light-for-glare).
Three instrumented launches of the Chapter 2 opening at 4K,
DLSS Performance, frame generation off, isolate the stages.
Compare the mean linear luminance of the first frame with the
fifth. Use the sill at (274, 440)–(424, 542) so the whole box
maps to input texels. The narrow strip is (270, 492)–(434, 518).
The display column uses linearized HDR10. These percentages
describe changes within a stage. The stages use different units.

| Mode | Region | Into RR | Out of RR | Display |
| --- | --- | ---: | ---: | ---: |
| PT | Sill | −0.5% | −12.6% | −11.3% |
| RT | Sill | −3.9% | −14.3% | −10.7% |
| PT | Narrow strip | +1.6% | −20.4% | −12.4% |
| RT | Narrow strip | −3.2% | −22.9% | −12.2% |
| PT, light sources recorded | Sill | −1.4% | −12.2% | −10.6% |

**Replaying the actual evaluation.** Copy all ten input textures
at `Evaluation::Submit` on the game's command list. Include the
depth plane, both colours, the three material guides, velocity,
specular hit distance, subsurface and blur. Record the matrices,
jitter, motion scale, pre-exposure, frame time, feature flags,
quality, preset, rectangles and reset. Copy the packed RR output
before motion blur. Match the evaluation ordinal to the present's
performance counter and the HDR film. Read the copies after the GPU finishes.

Use the game's Streamline copy of `nvngx_dlssd.dll`
(310.9.16), preset F, hardware
depth, packed roughness, 1920 × 1080 to 3840 × 2160, flags 0xB.
The game reset only frame one. Pre-exposure stayed at 1/128.
Repeatedly evaluating frame one with reset and zero motion on
the same feature gave eight distinct results before the first
recurred. Find the starting offset by comparing the packed
pixels. On a fresh feature, advance that many evaluations with
reset, then replay the recorded sequence. Offsets three for PT
and two for RT reproduced both runs exactly, including all six
frames (49,766,400 packed pixels per run). The third recording
matched at offset five. The offsets can change in another
launch. No extra evaluations run in game.

**Controls.** Recreate the feature at the matched offset for
each change. Removing the blur guide or fixing the frame time
at 16.67 ms left both sill changes within 0.1 percentage point
of the original. Removing specular hit distance, subsurface or
colour before transparency one at a time still left the first
frame 12.5–13.6% dimmer in PT and 13.0–14.4% dimmer in RT.
Reprojecting scene depth with the captured matrices agreed with
95% of the sill velocities to within 0.012 input pixels on each
frame after the cut.

Holding all of frame one's inputs constant at zero motion left
a gap of 1.2% in PT and 4.5% in RT. Resetting on all six real
frames reduced the gap to 0.3% and 2.1%. In that test the RT post started
21% darker and the lower right wall 30% brighter than on
frame five. Keep the game's motion
and reset. The largest sill change here occurred when RR accumulated
changing inputs across frames. This test cannot identify the
internal operation of the model.

**Sources before reconstruction.** A separate PT run recorded
the actual direct pass and the first scenery ray at each input
pixel. The direct sun averaged 12.20 against 12.46 total at the
sill on frame one, 12.45 against 12.64 on frame five, all
pre-exposed. Sunlight supplied 97.9–98.6% of the mean over the
six frames.

In that run, change just the two colour textures in a patch
around the sill, (128, 208)–(224, 280) in input pixels. Replay
the same six frames. With the measured direct sun alone there,
the reconstructed sill started 16.9% dimmer than frame five.
The measured sunlight itself started 2.0% dimmer.
Subtracting the sun instead and clipping at zero left it 1.8%
brighter. The original was 12.2% dimmer. These are separate
evaluations of a nonlinear filter. The direct pass was recorded
before the later colour effects, so subtraction is approximate.

At the post (40, 320)–(92, 710) and curtain
(136, 166)–(208, 432), direct sunlight was zero on all six
frames. Record the cached or traced light and do a separate
sun-visibility test at the actual first static hit. On frame
one, 306 of 5,070 post rays and 130 of 4,788 curtain rays had
sunlit first hits. The corresponding pixels carried 80% and
72% of the input luminance. On frame five the counts were 315
and 106, carrying 47% and 31%. By then 5,047 and 4,095 rays used
cached light. The shares count everything reaching those pixels,
including other bounces and reflections.

At the right wall sample every other input pixel in both axes
in the top and side boxes. Neither got direct sunlight.
Only 10 of 3,861 first hits on the top and 2 of 4,532 on the
side saw the sun on frame one. On frame five the counts were
12 and 3. The brightest 1% of samples on the side carried
65–82% of the region's input luminance across the six frames.
Check the first hits and the cells they use before changing
how the wall is lit.

### Input resolution at the Kalm window

Repeat shot five after the sun and chair changes. Use one launch per
mode and resolution. Hold both render-thread resolution limits at
50% or 66⅔% in a test build. Keep the same ray preset, 32 jitter
positions, preset F, 4K HDR10 output and frame generation off.
`chapter_tour.py opening --quality` changes the ray budget, so leave
that switch off. Check the feature key and the sizes on every evaluation.
Performance used mode 0 at 1920 × 1080 and Quality used mode 2 at
2560 × 1440. The first evaluation alone reset. All used 1/128 pre-exposure.

Use the [same boxes and matching procedure](#brightness-after-the-cut-to-the-kalm-window).
Weight partial input texels by the area inside each display box.
All values are 100 × (frame one / frame five − 1) in linear light.
The display column here predates the change to the 3:2 glare expansion.

| Mode | DLSS | Sill into RR | Sill out of RR | Sill on display | Narrow strip into RR | Narrow strip out of RR |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| PT | Performance | −4.8% | −12.1% | −9.4% | −6.5% | −21.8% |
| PT | Quality | −8.3% | −14.3% | +7.5% | −3.3% | −16.8% |
| RT | Performance | +0.8% | −13.6% | −10.9% | +4.4% | −16.4% |
| RT | Quality | −3.1% | −10.6% | +6.9% | +2.6% | −15.0% |

Replay each sequence at all eight starting offsets of the feature.
One offset per launch reproduced all six full packed outputs exactly,
respectively 4, 5, 2 and 2 in table order. Across the eight offsets,
the median narrow-strip changes were −23.7% and −18.1% in PT,
−18.0% and −14.2% in RT. The whole sill still started dim in
every replay. Its medians were −13.2% and −14.5% in PT, −12.8%
and −11.5% in RT. Both the incoming light and elapsed camera time
varied across launches. The offsets test sensitivity to the model's
starting state on one sequence each. They are not repeated launches.

To account for the change entering RR, compare the ratio of output
to input luminance on frame one with that ratio on frame five.
The median decrease on the narrow strip went from 18.5% to 15.3%
in PT and 21.4% to 16.4% in RT. This compares region means. A
moving highlight can also cross the edge of the box.

**Following the sill.** At each frame-one display pixel centre
read the nearest input depth with jitter accounted for. Project
through the inverse of that frame's view-projection and each
subsequent view-projection. Sample the packed RR output bilinearly
at the projected positions. Over frames two to five the 95th
percentile discrepancy between projected motion and recorded
velocity was below 0.02 input pixels in all four sill recordings.

| Mode | DLSS | Median movement by frame five, display pixels (x, y) | Tracked sill out of RR | Tracked strip out of RR |
| --- | --- | --- | ---: | ---: |
| PT | Performance | (10.15, 0.43) | −11.1% | −14.9% |
| PT | Quality | (11.87, 0.46) | −11.1% | −10.7% |
| RT | Performance | (4.93, 0.26) | −13.8% | −15.0% |
| RT | Quality | (6.79, 0.34) | −9.0% | −9.8% |

These are whole projected boxes. Surfaces can occlude one another
at an edge. A hard depth cut changed the sample set substantially
on the sloping sill, so check two more ways. Translate the whole
box by its median motion, or start at frame five and project back
to frame one. In both checks the sill still started 8.4–14.7%
dimmer. Box movement alone cannot account for the change.

### Width of the Kalm highlight

Use the four recordings above and their exact starting offsets. Before
each trial replay the unmodified six frames. In all 16 controls every
packed output pixel matched. In both colour inputs spread RGB in
one direction within (252, 426)–(444, 558). Use a Gaussian with
reflected edges and standard deviation 1.5, 3, 6 or 12 display
pixels, scaled to the input size. Keep alpha and all other inputs.
The sum in each channel of this box differed by at most 0.0027%
after rounding to half precision.

For this whole box, divide RR output by input on each frame and
compare frame one to frame five. The last column compares frame
five directly to the same frame without the filter.

| Mode | DLSS | Original | Horizontal, 6 px | Vertical, 6 px | Frame five change, vertical |
| --- | --- | ---: | ---: | ---: | ---: |
| PT | Performance | −9.0% | −7.3% | +1.7% | +26.5% |
| PT | Quality | −6.6% | −4.6% | +0.2% | +27.7% |
| RT | Performance | −12.0% | −10.1% | +2.7% | +22.0% |
| RT | Quality | −9.3% | −6.4% | +1.0% | +25.9% |

The narrow strip itself went from a 13.9–19.9% deficit to within
1.6% with the 6 px vertical spread. At 3 px, the whole box
overshot by almost 9% in both Performance runs. The distribution
of light across the narrow dimension matters to RR. The same
filter changes how much light it returns even after several
frames. Keep the original inputs. This is a sensitivity test
of the two colour textures together, with one camera sequence
per setting. It does not identify the model's internal operation.

### Glare at 4K DLSS Quality

The Quality runs reversed the direction of the brightness change
between RR and the display. The glare counter recorded zero replacements.
At the actual expansion draw in RT, the source size at byte 480
was 1280 × 720. The full viewport, scissor, target and inverse size
at byte 712 agreed on 1920 × 1080. Both origins were zero. The
multiplier was 0.072. The previous guard only accepted a 960 × 540
source for this target.

For the 3:2 expansion each source texel now averages a 3 × 3 area of
the reconstructed 4K picture in linear light. The footprint in
`GlareExpansionPS` gives each consecutive pair A, B the three values
A, (A + B) / 2, B on each axis. One thread handles both axes for
one 6 × 6 display block. Apply the clamp and multiplier to the nine
results. Keep the 2:1 path's four bilinear taps. Test both axes and
the entire block size. A change of source grid invalidates the
prepared copy even if the output size and multiplier stay the same.
Other ratios and incomplete blocks keep the game's draw.

`motion_blur_test --gbv` checks the exact packed pixels for a constant
field and three impulses, including two opposite corners, mixed axes,
fractional sizes and switches both ways on one target. The median
4K dispatch and copy over 15 warm runs took 0.068 ms at 3:2 and
0.030 ms at 2:1. These are isolated costs.

**Display results.** Repeat both modes at 4K Quality without the
input and output readbacks. Use five full HDR frames per shot,
one launch per build and mode. Check that the glare counter went
from no replacements to all draws over the time of shot five's
five frames. Use the [same 0.10 PQ test and regions](#using-reconstructed-light-for-glare).
The counts compare frame one with frame two. A cluster can cover
several pixels.

| Mode | Wall | Left including bench | Floor | Sill, frame one vs five |
| --- | ---: | ---: | ---: | ---: |
| PT | 51 → 0 | 31 → 0 | 0 → 0 | +8.9% → −8.4% |
| RT | 85 → 0 | 19 → 0 | 17 → 0 | +8.9% → −6.7% |

For the other three transitions in these regions only the previous
RT wall had any severe pixels, 13 from frame two to three. Extending
the neighbour search 12 pixels outside each crop changed the previous
PT left count from 31 to 30. The corrected counts stayed zero. At the
lower 0.05 PQ threshold this extension also accounted for ten changes
on the right edge of the corrected RT left crop on frame one. Fourteen
pixels still crossed 0.05 on the window divider on frame four.

Over the full first transition of shot five, including moving
edges, the count over 0.10 PQ went from 532 to 14 in PT and
437 to 2 in RT. Those counts cover pixels, not distinct flashes.
The 4K Performance checks used the ordinary binary with no
test controls. In both modes there were zero severe drops in
the three fixed regions on all four transitions, as in the
earlier sun and chair build. The sill started 9.6% dimmer in
PT and 12.4% dimmer in RT. These results apply to the measured
cut and display settings. The first shot had repeated frames,
and the moving weapon in shot six crosses the same threshold.

In shot three the mean lampshade brightness on frame five went
from 324.7 to 325.2 nits in PT and 324.6 to 325.0 in RT. On the
adjacent wall in shot four the figures were 290.6 to 290.3 and
289.6 to 290.2. The spots cleared in the measured regions. The
sill still brightens over the first few frames.

**Shot four, collar.** The largest decrease at the neck in one
corrected Quality PT launch covered 3,929 connected pixels over
0.05 PQ. Match the first picture in each film against the surrounding
550 × 370 crop at (1300, 1020) by normalized correlation. Use the
same shift for the following frames. A 17 × 17 patch centred on
(1542, 1181) went from 17.1 to 3.1 to 6.6 nits in this run. It went
from 16.0 to 16.3 to 12.3 before the change. Earlier Performance
films also varied here. In one PT film it went from 15.8 to 5.9
to 6.1 nits.

A second corrected Quality PT run copied the same region at four
stages. Match all six evaluations by present tick. The patch moved
two pixels right and one up between launches (correlation 0.989).
The sharp dip did not repeat. From frame one to two, diffuse albedo
changed +0.3%, colour entering RR −25.7%, RR output −17.1% and
the picture after motion blur −18.0%. The display went from 17.2
to 12.8 nits. Some darkening was already present before glare in
that run.

### Short rays at the collar

A later Quality PT run reproduced a sharp drop. Read the GPU
results at (960, 720)–(1088, 848) in the 2560 × 1440 input.
Match the lighting frame to the RR evaluation, then to the
present tick. All 144 input texels overlapping the 17 × 17 display
patch were skin on each of the six frames. Weight texels by
overlap. The first three display values were 15.12, 3.55 and
6.97 nits. On the first two frames the sun and direct lamps
contributed zero here. Diffuse albedo rose 0.2%. Nearby diffuse
light fell from 0.1772 to 0.0392, distant diffuse rose from
0.0410 to 0.0472. Colour into RR and colour out both fell 61%.
The diffuse light and RR values are linear and pre-exposed.

On another run 346 of 576 rays hit moving geometry on frame
one and traced the light there. On frame two 349 did so and
all used the moving cache, with two samples per cell. Median
distances to those hits were 1.63 and 1.71 cm respectively.
One cell supplied 74 of the 349 hits. The four diffuse rays
per pixel do not drop to two until frame three.

To check the cache, repeat each cached path from its original
seed and direction, tracing the light at its own first hit.
Keep the ordinary result in the picture. In the original PT
control all 359 character hits on frame two shared 52
cells. The patch got 41% of the near light of the repeated
paths, then 36%, 40%, 33% and 43%. On the first frame the
cache was cold. There is no independent comparison there.

For a hit on a person allow the lower bound of the cell size
to go two levels finer, still limited by distance to the camera.
At this range that allows 2 cm cells in place of 8 cm. Keep
the upper bound and wide fallback. In a separate PT launch
the frame-two ratio was 82% and frame three was still low at
51%. Pool the radiance from character hits in the surrounding
32 × 32 input texels on frames two through six. Select rays
whose first hit was both moving and on a person. The control
gave 40.5% of the fresh result across 7,664 hits. The finer
cells gave 72.8% across 7,615 hits. For rays longer than 4 cm
and at most 8 cm the figures were 19.9% and 80.4%. Halving
the minimum and distance scale again and aiming for shorter
cells gave 74.2% overall. These are different launches with
a same-ray comparison in each. The fresh estimates themselves
have sampling noise.

**Display check.** Use ordinary builds at 4K DLSS Performance,
frame generation off. Match the 17 × 17 patch as above. For
the larger region take (1400, 1080)–(1650, 1300) with the same
offset. Count pixels there that lost more than 0.05 PQ on the
first transition after a 12-pixel search on each axis. Compare
the previous glare preview to the finer cells. Record six shots
in full, then repeat PT with a crop of (1248, 64)–(3552, 1440)
through shot five, in reverse build order.

| Run | Previous, nits on frames 1–5 | Finer, nits on frames 1–5 | Pixels over 0.05 PQ |
| --- | --- | --- | ---: |
| PT | 12.37, 4.49, 6.88, 7.61, 7.37 | 13.73, 10.85, 11.25, 11.72, 11.58 | 1,399 → 0 |
| PT repeat | 13.76, 11.08, 12.05, 11.98, 10.98 | 15.55, 9.86, 8.67, 9.28, 9.86 | 1 → 0 |
| RT | 15.80, 11.61, 9.18, 8.31, 8.12 | 13.60, 14.27, 13.42, 13.12, 13.12 | 5 → 1 |

No collar pixel crossed 0.10 PQ in these six films. In the
second PT pair the finer cells had a larger first drop. The
fresh-ray comparison supports the change, but the displayed
brightness still varies between launches. The 82% drop at
Quality was a separate run.

In shot five of the new full films the wall, left and floor
had zero drops over 0.10 PQ on all four transitions. The sill
started 12.4% low in PT and 8.3% low in RT. The dark wall went
from 2.22 to 2.74 nits in PT, then 2.31 to 2.34 on the repeat.
The corresponding previous wall readings were 1.93 to 2.03
and 3.13 to 3.18. Keep checking gradual shifts separately.

Across each full picture the counts over 0.10 PQ for the
first distinct transition in shots two through six were
0, 0, 0, 20 and 10,937 in PT and 0, 0, 4, 0 and 5,473 in RT.
The 20 in shot five were four small highlights on shelf
objects. In shot six bands along the sword, curtains and
other moving edges crossed the threshold in both builds.
The first shot included duplicate frames.

### Sampling the sun disc at a cut

A newly seen scenery pixel traces four rays when the soft sun
is active. Pairing ring `k` with sector `k` put every sample in
four of the sixteen equal-area parts of the disc. The other
twelve had zero probability. Use the same scrambled Sobol
points as for bodies, mapping the first coordinate through
a square root for the radius and the second to the angle.
The single ray on established scenery and both body counts
keep their old sequences. The number of rays stays the same.

Compare the old and new four rays with 128 rays from an
independent scramble at the **same** receiver, in the same
direct pass, at the start of each of six shots. Use PT, the
same Kalm opening and settings as above. On an eight-pixel
grid keep newly seen, soft-shadowed scenery where the pass
traces the sun. Exclude unshadowed fallbacks. Compute RMSE
in sun visibility over the union of pixels where either
estimate differed from the reference.

| Shot | Sampled | Differed | Previous | New |
| --- | ---: | ---: | ---: | ---: |
| 1 | 22,952 | 546 | 0.1396 | 0.1336 |
| 5 | 31,629 | 48 | 0.1579 | 0.1422 |

The other four shots had no differences. Test all 3,825 input
pixels of the sill separately in shot five. Eight differed.
Mean visibility was 0.08902 with the previous sampler, 0.08915
with the new one and 0.08896 with 128 rays. This correction
addresses biased shadow edges and leaves the broader brightness
change open.

`fit_seen_test --part fit --gbv` checks the live sampler over
256 frames. For each set of four samples check all four rings,
all four angular sectors and all four quadrants in squared
radius and angle. Over the sequence, require all sixteen
ring and sector combinations at every test pixel.

**Sun sampling change alone.** Repeat the opening once per mode without
readbacks, five HDR frames per shot. With the earlier 101-row
sill box the first frame was 10.1% dimmer in PT and 7.6% dimmer
in RT than the fifth frame. Independent launches vary. The post
was 8.7% brighter in PT and 11.0% dimmer in RT. The curtain
was 6.6% and 9.9% dimmer.

The wall, left and floor regions had no drops over 0.10 PQ
from the first to second frame. Elsewhere in shot five, 29
pixels crossed that threshold in PT and 21 in RT. The largest
changes were on the fireplace. Motion can also exceed this
fixed screen-space test, especially on the moving weapon in
shot six.

On the RT floor, 2,155 pixels dropped over 0.05 PQ from frame
three to four and two exceeded 0.10, at (247, 1458) and
(231, 1461). The dark patch also appeared in the preceding
preview in PT, with 2,198 pixels over 0.05 from frame two to
three in a separate launch.


### Chair shadow after the Kalm cut

In a diagnostic RT build, record the first scenery ray for
every input pixel in (48, 640)–(240, 800). This is the origin,
hit position, instance, mesh, primitive, hit distance and
whether the instance is in the dynamic part of the scene.
Match the six evaluations and presents as for the window.

For the 875 inputs under the chair, display box
(224, 1420)–(274, 1490), the direct sun stayed at zero
and mean pre-exposed lamp luminance rounded to 0.00084
on all six frames. The counts of rays hitting a dynamic
surface within a metre were 0, 0, 37, 55, 53, 52. In the
larger 30,720-pixel sample there were zero such hits on the
first two frames and 1,665 on frame three. All 1,665 hit a
single mesh. The floor patch dropped from 5.98 to 1.21 nits
between frames two and three in this run.

The chair already appears in the first game image. Project all
1,797 hits on that mesh in the larger box on frame three back
into the recorded depth using each frame's matrices and jitter.
Of 926 hits within 3 cm of frame-three depth, 871 also agreed
with frame-one depth within 3 cm. Camera motion or a chair
entering the picture cannot explain the delay.

The one-second log window spanning the transition in that
run peaked at the default 64 builds per present and counted
699 section waits. A window can include more than one shot
and the same section may wait more than once. Use the ray
records to date the shadow.

Repeat the RT recording with `BlasBuildsPerFrame=256` for
this control only, still 524,288 triangles. The chair appeared
in the trace on frame one. With that evidence, try a smaller
change just on the cut. The table gives the counts within
one metre in the same 875 inputs and the mean luminance of
the corresponding HDR box.

| Build limit | Nearby dynamic hits, frames 1–6 | Nits, frames 1–6 |
| --- | --- | --- |
| 64 | 0, 0, 37, 55, 53, 52 | 5.93, 5.98, 1.21, 1.37, 1.38, 1.33 |
| 256 | 71, 83, 69, 77, 67, 71 | 1.20, 1.18, 1.14, 1.15, 1.15, 1.15 |
| 96 on a cut | 79, 71, 78, 72, 83, 70 | 1.25, 1.26, 1.26, 1.24, 1.24, 1.23 |

The default now permits up to 96 total builds in the present
where `NoteShot` sees the cut. Only a new or changed character
or prop shape can use the extra 32. A frame's triangle limit,
the first build reservation and the ordinary limits for
maintenance and environment work stay in force. An explicit
`BlasBuildsPerFrame` applies even at a cut. The CPU test in
`capture_state_test` exercises these scheduling boundaries.

This still leaves waits in a busy scene. The 96-build run
counted 666 section waits in a window around the cut. Each
launch also has its own ray samples and timing. The evidence
here is for the measured patch during this shot.

**Clean build with both changes.** Repeat five full 4K
HDR10 frames per shot, once per mode, DLSS Performance.
Separately for each consecutive pair, subtract the maximum
PQ in the next frame within 12 pixels in both axes. Count
differences over 0.05 and over 0.10. The columns below refer
to the same 50 × 70 patch, using the surroundings when looking
for a match. Both versions sample the whole sun disc.

| Run | Mean nits, frames 1–5 | Drops over 0.05 / 0.10, all pairs |
| --- | --- | ---: |
| RT, 64 | 4.734, 5.131, 5.365, 1.923, 2.820 | 1,362 / 2 |
| RT, 96 on a cut | 1.435, 1.422, 1.455, 1.519, 1.555 | 0 / 0 |
| PT, 64 | 4.945, 4.996, 5.018, 5.103, 4.488 | 0 / 0 |
| PT, 96 on a cut | 1.311, 1.331, 1.344, 1.363, 1.376 | 0 / 0 |

An absent shadow that stays absent also scores zero drops.
Look at the chair legs on the first frame. They cast shadows
from the start in both new films, with the edges sharpening
over the following frames. In those films the larger floor
region had no drops above 0.05 in any pair.

Across the whole fifth shot the counts over 0.10 in the
four pairs were 7, 0, 6, 8 in RT and 7, 2, 0, 0 in PT.
The largest first-pair change in RT was at (2222, 390)
by the fireplace. In PT it was at (1276, 612) by the
table plant. The largest clusters in both ran along the
mantel. On the other shots the disappearing loading symbol
and moving weapon also trip this test. The sill still began
11.9% dimmer than frame five in RT and 10.3% dimmer in PT
in the 101-row box. These films give no clean frame timing
comparison.

**Shot three.** Check the dark hanging fabric in display box
(166, 785)–(194, 869), with the panel at (220, 785)–(248, 869)
beside it. A PT run showed a spike on the second frame.
The patch went from 0.25 to 2.17 to 0.80 nits while the
panel went from 13.08 to 12.81 to 12.33. None of 35 earlier PT
and 17 earlier RT recordings of this shot showed a second
frame brighter than both neighbours in that box. Some older
builds had a bright first frame there. The recordings include
different builds and diagnostics.

Repeat the same clean binary twice in PT with only a 480 × 928
crop of the 4K display recorded. Force the original count on
one launch. The log confirmed a peak of 64. The chair no
longer cast a shadow on frame one and the floor took 4.14,
4.37 and 3.14 nits on frames one to three. The hanging fabric
took 0.25, 0.33 and 0.85. With the default again, peak 96,
the shadow returned on frame one and the patch measured
1.53, 1.59 and 1.59 nits. The fabric measured 0.26, 0.39 and
0.91. Neither repeat reproduced the second-frame spike.
Its origin remains open.

The GPU validation suite passed all 25 cases. Against the
stored text baseline 17 matched. Against the results saved
before the sun change, the only normalized difference was
one line in `direct_history` counting pixels seeing part of
the sun. The count in the lower half of the first frame of
a cut went from 780 to 741. The baseline was left in place.

### Returning to the inn door

The first two visits used the 6 m candidate. Use `kalm_inn.sav`
and PT Performance. Look at the windows (−9°, 5°)
until the houses are visible. In five half-resolution frames the
window pane measured 270 display nits and the wooden divider 2.1.
Turn to the door (170°, −8°), freeze the clock, wait 1,510 renders
and take six native frames, every second present. Look toward 90°
and return. For the first pass take the next six after 250 renders.

Match the two vertical panels at (2178,816)–(2240,1244) and
(2034,804)–(2092,1242) by correlating log(1 + luminance in nits)
on a 24-pixel surround. The return camera was 0.6° off, a 24-pixel
shift. The matches scored 0.99. The panels went from 1.84 to 1.48
and 2.15 to 1.52 nits. The nearby wall at (2470,528)–(2660,872)
changed from 13.11 to 12.83. The eye factor stayed at 8 and the
pre-exposure at 1/128. This is local variation.

**Longer repeat.** On a second load take six frames after 250
renders on each side of the turn, then another six after 1,248 more
renders. Hold the return for 880 more. The headings were 170.2°
and 169.5° at −9.2° pitch. Shift the two panel boxes by (+32,+1)
on return. The eye and pre-exposure stayed at 8 and 1/128.

| Median display nits | First hold | Before turn | Return | Equal wait | Extra hold |
|---|---:|---:|---:|---:|---:|
| Right panel | 1.99 | 1.83 | 1.29 | 1.32 | 1.32 |
| Middle panel | 2.33 | 2.16 | 1.37 | 1.42 | 1.42 |
| Nearby wall | 11.95 | 12.18 | 14.01 | 13.86 | 13.45 |

The late panels were 28% and 34% dimmer even at matched waits.
Cloud's arms are folded in the first view and down in the second.
Both the camera and shadow casters changed. Compare identical poses
and the direct, diffuse and reflected inputs before assigning the
difference to the renderer. This test does not establish the cause
of the cinematic dimming.

For a session that starts before the first water pipeline has been
seen, use `tools/check_lighting_session.py LOG --mode pt --dry-start`.
`ReportWater` emits nothing until the game has created a water
pipeline. This option still checks the other passes from the start,
requires a later report and rejects missing subsequent reports. It is
unavailable for the flight check. In the first pass the initial 30
of 154 measured windows had no water reports. The game used its
own lighting for 51 of 7,694 frames after a geometry mismatch.
All 7,200 sampled Ray Reconstruction evaluations ran without fallback.
Three water binds used the game pipeline while the clones compiled.

For the repeat the game supplied 35 of 9,681 lighting frames. No
fallback occurred in 9,000 sampled Ray Reconstruction evaluations.

**Final 24 m build.** Repeat the longer test. The door started
36 pixels farther right, heading 169.3°, then moved left by 35 on
the return, heading 170.1°. Pitch was −8.1°. On the two vertical
panels use offsets (−35,−2) and (−35,−1) on return, respectively.
Both correlation scores were 0.98. The right panel went from 2.10
to 1.46 nits, the middle panel from 2.39 to 1.56. After the extra
880 renders they measured 1.46 and 1.55. The nearby wall went from
13.11 to 13.39 and 13.14. Exposure still held steady, but Cloud
moved his hands from his sides to his hips. The reduction persisted
with the opposite camera offset. The source remains open.

The final replay covered 9,844 lighting frames with 34 game fallbacks
on geometry mismatches. The first 30 reporting windows preceded the
first water pipeline. Three early binds used the game shader. After
that, 507 water draws and passes matched. All 9,000 sampled
reconstruction evaluations succeeded.

## Chapter openings, and a level that streams in

- **Every chapter's first minutes** without playing: `tools/chapter_tour.py record FOLDER CHAPTER`
  starts it from the menu of `cleared_ship.sav` and films the game's light, PT and RT by turns, then
  the first frames after the opening's camera cuts. `sheet` and `cuts` lay them out. The camera moves on
  between the pictures of a round, so compare what is lit how, not the mean values.
- **Chapter 6 is the test of streaming**: the camera flies into a harbour while its details come in
  (`6 --rounds 12 --settle 24 --cuts 0`, two minutes; `--also "def:path_traced=0,gi=0,reflections=0"`
  adds the shadows and AO profile). Dark patches on walls that the game has none on are ours, but look
  first whether the game draws the wall whole yet.
- **Whether our scene is whole** is in the log, and `tools/measurements/scene_log.py` puts it in a line (printed after each tour):
  over 95% of the judgements against the picture should go well. The airstrip of Chapter 10 had 27% when its ground was
  missing, in a cutscene that looked right. So let a tour run on into the play that follows (`--wait`), and judge it by
  that line before the pictures.
- **What stands in the way** is in the same folder. `check_N.bin`, once a second, holds the distance to
  our scene and to the drawn surface for 480 x 270 points and what the ray met
  (`RayTracing/tools/check_image.py`). The log line "ours stands before the drawn surface" names the
  meshes and props. The film's files are written some 3 s after their pictures were taken, so match a
  check to a picture by its view, not by the files' times.
- **Offline**: `street.stale` lights a saved street with our scene five details behind the game's,
  `street.environment` chooses what an instance table holds, `prop_masks` cuts props out by their masks, `strands` a
  character's fur by its two. (`export_draw_masks.py` writes its masks into `<scene>-draws`. `export_meshlet_draws.py`
  copies that folder to `<scene>-world-draws`, so run it after, or copy the masks there too.)

## Dense rooms and moving cameras

The light replay accepts three exports from `rdc_lights.py` and the
View of the first. Run `RayTracing/tools/rdc/replay_lamps.py FOLDER
VIEW kalm-lights bridge-lights ship-lights`. It labels light volume
draws by their geometry and compares the captured constants, shader
selection and distinct sources against the renderer. In the ship
hall, 538 radial draws describe 529 lights. The original limit of
512 left the same 17 out on every update. The upload now holds
1,024 plus the same number going out. This costs 8 MiB across the
128 upload slots and 4 KiB more per slot of the direct lighting
remap. A full turnover must keep the old lights fading in the same
frame as the new set arrives.

The search by position still takes the first eligible match, even
across a cell boundary. At the old limit a side by side CPU replay
with shuffled, duplicated and moving lights gave byte identical
retained lights and remaps for 2,100 updates. On the same ship data,
a local timing of 1,000 updates after 200 warmups gave 0.28 ms median
before and 0.07 ms with the larger list. This measures list maintenance
alone. In the live ship view, the median log timing for the lamps
step went from 0.36 to 0.18 ms across 108 and 69 one-second windows
respectively. The repeated count dropped from 17 left out per frame
to zero. The median brightness of 55,116 border highlights stayed
within 0.15 stop of the 64.4 nit game control in RT and PT at both
presets. Keep frame rate comparisons separate.

On the bridge the lamps nearest a bright rock face were both small
unshadowed game lights. In a fixed 4K view 22,659 pixels lost over
0.75 stop in PT while agreeing across the game controls. Their median
went from 34 to 9.84 nits. Keeping only the game's direct light there
gave 33.93, keeping only PT direct gave 10.0. In a matched depth
capture, sample the segments toward each of the two lights, excluding
the last 60 cm. On surfaces facing a lamp and losing over 1.4 stops,
83.8% and 99.4% respectively had intervening foreground in the
camera depth. On clear paths the median losses were 0.049 and 0.033
stop. This supports keeping the occlusion. A single camera depth
cannot prove every hit or rule out geometry behind it.

## Water material lifetime in 0.0.15

A saved colour and normal should begin fading at age 240 and expire
at 480 rendered frames. In 0.0.14 the clock advanced at the frame
boundary and at every water draw. The Chapter 12 river gave one to
three draws per frame. Every one of 3,923 successive stamp differences
was one plus the draw count. In 0.0.15 all 3,931 differences were one.
Learning and tracing read the same clock. The distance, plane, normal
and age tests in the shaders are unchanged.

The `water_detail` test now advances the production clock for 512 frames
through 24-bit stamp wrap, with one to three draws and one to six
presents per frame. Two extra surfaces leave view. One stays away and
one returns at frame 360. Check the complete fade, the refresh and
the eight-frame window for learning after the last draw.

### River turns in 0.0.15

Use `ch12_bronco_river.sav`, 4K HDR10, DLSS Performance and fixed 2×
generation. The private diagnostic builds read back an 80 × 45 grid
at 24-pixel spacing in the 1920 × 1080 view. Keep only water samples
written in the current frame. For the same hit, compare the material
weight to the weight with age set to zero. Sum both over the sample
set before dividing. Both weights use eight bits. This measures reuse
of saved material, independent of final picture brightness.

With the camera still and only learning paused (`capture_test=57344`),
the last nonzero weight in 612 rendered frames moved from index 235
to 472. At index 239 the old clock left none of 459 strong matches
above half weight. The new one left 444 of 487 above half weight.

On a separate turn away and back, compare the final 32 rendered frames.
Off-screen hits project outside the current clip rectangle or behind
the eye. Each build ran in its own session.

| Retained material weight | All hits, 0.0.14 → 0.0.15 | Off-screen hits, 0.0.14 → 0.0.15 |
| --- | ---: | ---: |
| RT | 93.6% → 97.6% | 94.2% → 96.1% |
| PT | 93.2% → 96.3% | 94.8% → 96.8% |
| PT with learning paused for 286 frames | 0% → 72.9% | 0% → 4.7% |

In the paused turn most of the regained weight at the end was on
surfaces back in view. Matching records may already be old when
learning stops. A miss still uses the environment. Unseen surfaces
cannot supply learned detail.

For the final picture use `tools/measurements/water_motion.py` with
`--stability compact`. Track the rock and cliff independently within
each session. Each turn has 96 samples at every other present. The
table gives the largest absolute change in the left cliff's mean log
brightness in stops, in launch order. These runs used the two clean
add-ons. The first run's separate support overlay stopped at 93 of 96
frames when the writer fell behind. Exclude it and omit the overlay on
repeats. All twelve picture turns completed.

| Build and run | RT | PT | PT with learning paused |
| --- | ---: | ---: | ---: |
| 0.0.14 A | .0427 | .0291 | .0566 |
| 0.0.15 A | .0533 | .0485 | .0613 |
| 0.0.15 B | .0487 | .0398 | .0631 |
| 0.0.14 B | .0530 | .0432 | .0438 |

Live results overlap. Both paused cliff peaks were higher on the new
build. Wave phase and camera timing vary. Keep the corrected lifetime
and continue testing moving foreground occluders and long crossings.
These runs do not establish a reduction in flicker.

### Costa shallows in 0.0.15

Use the local Chapter 7 beach save `ch7_costa_shallows.sav`. Check
the view on load. The sand test was at 224316, −116089, 401 with
heading −90.8 and pitch −20.5. Freeze the game clock and switch the
existing 16 cm fade off, on, on, off (`capture_test=1, 0, 0, 1`),
settling for 108 presents per step. This compares settings within
0.0.15. The fade measures thickness along the camera ray.

Crop (1376, 340) to (2688, 936). Average the last eight of ten frames
in linear RGB, take log2 of luminance in nits plus .05, then blur at
sigma 2. For each local row 300–504 take the strongest absolute step
eight pixels apart within 100 pixels of x = round(1730 − 2.12 y).
Report the median across rows in stops.

| Mode | Fade off, first and last | Fade on, middle pair | Reduction from the pair means |
| --- | ---: | ---: | ---: |
| PT | .1777 / .1893 | .1290 / .1208 | 32% |
| RT | .1824 / .1901 | .1139 / .1194 | 37% |

At the boots, swimming and standing in deeper water, repeat with
the last six of eight frames. In each crop the 95th percentile of
the absolute mean paired change was below that of the half-difference
between the two paired changes (PT .010–.011 vs .015–.017 stops,
RT .012–.016 vs .018–.027). The moving PT runs sampled every fifth
present. The inspected frames show submerged legs, splashes and a
shadow on the sand through entry and return. Check steep rocks,
other banks and shallow pools separately.

Facing the beach at heading −150.6 and pitch −12.1, the palm patch
measured 49.7 and 47.5 nits in PT and 25.4 with reflection radiance
suppressed. Over Barret's submerged legs in a closer crop, RT with
Reflections off gave 31.4 and 30.8 nits. Reflections on gave 7.8 and
7.3. Disabling learned materials gave 7.8. Suppressing reflection
radiance gave 2.0.

A separate diagnostic run from 226458, −116480, 270 at −150.7, −11.7
sampled the first committed hit before mist. In the 1280 × 720 preview
use (405, 400) to (473, 450) over Barret's legs. All 15 sites over
21 rendered frames in each of two frozen takes hit off-screen static
scenery, median distance 72.93 m. The patch immediately to the left
also hit dim scenery. The control over Cloud's legs missed at all 15
sites in both takes. The game supplies its environment there. The
brightness difference between a distant hit and a miss still merits a
comparison with the lighting of that scenery. No character adjustment
was made.

## Chapter 12 river contacts (2026-12-30)

Private lighting build 8772fcdcba0a2486, 4K HDR, DLSS Performance.
Use `tools/drive.py` with `ch12_bronco_river.sav`, PT and the installed
Adaptive FG settings (4× counted near the final stop). The local run is in `captures/river-contact`.
Freeze separately at each stop, resume before moving. Confirm the camera
from the log and the waterline visually before using these fixed guides.

| Prefix | Camera | Heading, pitch | How to get there from the last stop |
|---|---|---|---|
| rock | -37607 112623 877 | -105, -10 | Initial view, leave the controls alone |
| float | -36492 111866 994 | -141.4, -13 | Tilt down to -30, back to -14, turn -5 for 1.16 s |
| bank | -39194 98965 1317 | 153.8, -22 | W 2 s, S 0.9 s, face -164, tilt -22, face 154 |
| cliff | -41313 99407 1330 | -165.5, -22 | A 1.1 s, W 0.85 s, S 1 s |
| touch | -42938 98253 1969 | 153.6, -41.4 | A 1.1 s, W 1.55 s, S 1 s, wait 1 s, W 1.1 s, tilt -41 |

Use the six suffixes and settings below from the Costa fade test with
the crop for each prefix in `tools/measurements/shoreline.py` (RIVER). Keep all 12
frames after 90 settling presents per step. At touch add eight frames
of PT geometry support, capture_test=16384. That view separates water
from the rock and aircraft but does not measure the fade weight.

Run `tools/measurements/shoreline.py captures/river-contact` with the analysis Python.
Average the last eight frames in log luminance, blur at sigma 2 pixels,
then sample ±48 pixels vertically around each guide. The PT change
is the 95th percentile absolute difference between the two pair means.
The repeat column takes the larger absolute A/A difference per pixel
before taking the 95th percentile. RT has only one off/on pair. The
step is the median over columns of the strongest eight-pixel vertical
contrast in the band. All values are in stops.

| View | PT change | PT repeat | RT change | PT step off → on | RT step off → on |
|---|---:|---:|---:|---:|---:|
| rock | .021 | .020 | .036 | 1.697 → 1.702 | 1.903 → 1.918 |
| float | .064 | .041 | .026 | 1.510 → 1.507 | 1.212 → 1.194 |
| bank | .019 | .019 | .033 | .562 → .562 | .551 → .560 |
| cliff | .025 | .027 | .027 | .621 → .630 | .563 → .573 |
| touch | .027 | .026 | .026 | .645 → .655 | .535 → .545 |

PT changes at the four static rock contacts were close to repeat
variation. The strongest step can also be a rock detail. There is
no clear evidence of a softer boundary on these steep banks. Keep the
16 cm setting for the sand benefit below. The float moved despite
freezing the game clock. Translation fits to its nose drifted from
(0,0) to (+0.247,-0.210) pixels across the four PT takes. The largest
differences follow the lip above the water. Repeat with interleaved
controls before attributing that change to shading. The motion of the
boat and wake during crossings needs a separate test.

### Interleaved pontoon repeat

On the same build and save, wait 12 s, tilt to -30, wait 1 s, tilt to
-14 and face -141.4. The repeat reached -140.8°, pitch -13.7°. Check
that the float still crosses the guide and the subtitles stay below
the band. Freeze for PT, resume, then freeze separately for RT with
reflections enabled. Use the float crop above for eight steps per mode,
named pt0–pt7 and rt0–rt7. Set capture_test to 1,0,0,1,0,1,1,0 in each.
Run `tools/measurements/shoreline.py captures/river-float-abba`.

Compare the mean of the four fade-on takes against the four off.
The repeat control takes half the difference between the two blocks'
on-minus-off results. The middle control compares the central four
takes against the outer four. Both cancel the fade and linear drift.

| Mode | Largest fitted displacement (px) | Fade p95 | Repeat p95 | Middle p95 |
|---|---:|---:|---:|---:|
| PT | .030 | .0094 | .0094 | .0123 |
| RT | .119 | .0066 | .0069 | .0124 |

The larger PT difference at the lip did not repeat above the control
variation. Keep the current shading. These holds do not test a moving
wake or eliminate other lighting changes between takes.

### River frame times with the fade and material cache

Use the analysis Python, a new folder and the Chapter 12 river save.
The replay temporarily installs the specified build and starts the game.
For an existing recording omit `--replay` and its argument.

```
python tools/measurements/water_cost.py captures/river-cost-repeat --replay build/CombinedLighting/FF7RebirthMods.addon64
```

Wait ten seconds, turn left with `water_motion.turn(-10,70)`, wait four
seconds and check `view.jpg`. Keep the camera still, fixed 2× generation,
uncapped, 4K HDR Performance. Run full RT then PT. Use PresentMon QPC
times and the saved clock pair to match the capture log. Verify water
draws, lighting and the present stream before scoring. Every step has
610 settling presents and one 32 × 32 capture to mark the end. Drop the
first 1.6 and final 0.1 seconds from each step.

Use four blocks in order ABDC, BCAD, CDBA, DACB. Each configuration
occupies each position once. A bypasses both features (32769), B keeps
the fade only (32768), C keeps the material cache only (1) and D enables
both (0). These controls leave the 32 MiB table allocated. The cache
comparison includes learning and shading. The fade comparison changes
the contact weight while keeping the patched shaders installed.

Build 8772fcdcba0a2486, two fresh sessions (`river-factorial`,
`river-cost-repeat`). Mean milliseconds between presents, equally
weighted across four blocks. Each cell had 410–420 measured intervals
per block. The final column is the paired change in each run.

| Session | Neither | Fade only | Cache only | Both | Both minus neither |
|---|---:|---:|---:|---:|---:|
| RT 1 | 8.729 | 8.753 | 8.785 | 8.780 | +.051 |
| RT 2 | 8.671 | 8.665 | 8.714 | 8.734 | +.063 |
| PT 1 | 8.606 | 8.605 | 8.653 | 8.638 | +.032 |
| PT 2 | 8.553 | 8.569 | 8.606 | 8.584 | +.032 |

Averaging over both fade states, cache use added .041 and .056 ms
per present in RT, .040 and .034 in PT. Fifteen of the sixteen paired
block estimates were positive. The fade effect averaged over cache
states was within .010 ms of zero in all four runs. The full range
across repeats of an individual configuration reached .160 ms.
Keep both features. These numbers describe the whole frame on this
river view with generation active. They do not isolate shader time,
VRAM allocation cost or frame delivery during fast travel.

## Shoreline fade (2026-12-29)

Private add-on 7f466ef50ad50d97. The two inspected shaders provide an
opaque depth texture and an exposed scene copy. For perspective reversed Z
the separation along the camera ray is the distance to water times
(water depth minus opaque depth) divided by opaque depth. The first clone
stores that ratio in its free alpha. Reject missing and foreground depth.
The trace sends a smooth contact weight in the unused fraction word on
non-projected hits and escapes. The final clone uses the underlying RGB
at contact and full water at 16 cm. This also softens refraction in that
strip. Zero trace status, unknown shaders and the projection diagnostic
do not use the fade. No new buffer or extra pass.

Follow Costa shallows below. Camera (224352,-116194,395), heading -91.1,
pitch -20.2. Freeze, then capture crop (1450,380)-(2800,940), 12 frames
each after 90 settling presents. Set reflections=1 throughout. Prefix line,
then suffix old, repeat, fade, again, rtold, rtnew. PT for the first four,
RT for the last two. Use capture_test=1,1,0,0,1,0. Resume the clock.
Run the analysis Python with `tools/measurements/shoreline.py captures/shore-fade`.
Check the framing before scoring. The tool averages the last eight HDR frames,
smooths log luminance with a two-pixel Gaussian and takes the strongest
eight-pixel horizontal change across the boundary, median over 205 rows.

| Shoreline contrast in stops | Previous | Fade |
| --- | ---: | ---: |
| PT | .148 / .150 | .109 / .109 |
| RT | .135 | .111 |

See before-after.png and line.png. The boundary softens and the sand
texture stays visible. Repeat at heading -150.6 pitch -11.2 for palm.png
and -91.1 pitch -20.2 in the water for legs.png. The reflections farther
out, submerged legs, splash and shadow remain visible. shoreline.mp4
shows separate wave phases and the walk, every third present replayed
at recorded speed. No frame cost measurement for this change. Check
other intersections including river banks before public release.

## Costa shallows (2026-12-29)

Add-on aa745b9fbbf49dea, 4K HDR, PT Performance. The local Chapter 6
promenade save stops at the beachwear check. Its view through the arch
is in captures/costa-shore. For access use drive.py with cleared_ship,
chapter_tour.to_chapter(7), and return through the town to the beach
stairs. First approach heading -25.5, pitch -27.5. Turn back near the
swimmers, heading -149, pitch -13 for the reflected palms. Return to
the sand and turn along the beach. Match camera (224407,-116270,394),
heading -78.9, pitch -22.1. The shots below use drive.py freeze, film,
run. Let the clock run between the two sequences. Keep the captures local.

Use the analysis Python with `tools/measurements/shoreline.py captures/costa-sand`.
See fixed.png for the first sequence, waterline.png for the second.
Check framing before scoring. The tool reports geometric mean nits and
the largest step in mean log brightness of three patches. At the same
camera within each sequence the wave boundary stays in place.

- First crop (140,390)-(1600,1095), 10 frames every other present after
  112 settling presents each. Use flive, fdark, fsupport, fagain in PT
  (capture_test 0, 24576, 49152, 0), then foff and frt in RT with
  reflections off and on. Dry sand was 92.06 / 91.50 nits in PT and
  91.79 with reflection blacked out. Shallows were 109.24 / 102.55 and
  83.88. Local material coverage there was low. Do not attribute all
  variation to reflections. The PT repeats differ on water.
- Second crop (100,360)-(1750,1260), 10 consecutive frames after 125
  settling presents per take. Use native (enabled=0), trace (PT), rtplain
  and rton (RT without and with reflections), native2 (enabled=0).
  Largest patch step below .005 stop. The sharp sand boundary is present
  in both original controls. Tracing adds the dark vertical reflection
  up to the boundary. See palms.png for a second angle.
- shoreline.mp4 contains five separate moving PT crops at recorded speed.
  Each covers 104 samples every third present. Wading, swimming, the
  transition to standing and walking along the edge retain the submerged
  body, sand, shadows and splashes where visible. The shore edge is still
  abrupt. Test a depth fade separately, checking the scene depth before
  refraction and rejecting foreground objects. No shoreline shader change
  in this check.

## Water settings (2026-12-30)

Chapter 12 river, initial heading −105°, pitch −10°, looking across the
water at the sunlit rocks. Build ea68399d7d5c0fb0, RT with GI, fixed 2× FG,
4K HDR. Wait 13 s after loading. Use the output of the analysis Python
`tools/measurements/shoreline.py --toggle-sequence` for FILM in the drive step
`matrix freeze wait=1 film=FILM run`. Run `tools/measurements/shoreline.py captures/river-toggle`
on the resulting folder with its ReShade.log. Verify the framing first.

Each setting gets normal, reflected light suppressed and support marked,
380 settling frames each. Average log brightness over the last six of
eight frames per probe, then take the median absolute change from suppressed
in a 220×106 reflection patch and a 170×75 dry rock patch, in stops.

| Mode and Reflections | Normal | Marked | Larger rock change |
| --- | ---: | ---: | ---: |
| RT off | .020 | .012 | .015 |
| RT on | .776 | 3.171 | .030 |
| PT off | .769 | 3.158 | .024 |
| PT on | .775 | 3.162 | .030 |
| Return to RT off | .019 | .012 | .013 |

After excluding the first telemetry window per step, all water draws
ran the pass in PT and RT with Reflections on. Both RT off controls
ran zero. Require less than .1 stop in inactive water and at most .1
on rock, over .3 normal and over 1 marked on active water. This tests
settled settings in one view. Loading and transition frames need separate checks.

## Replacing a water reflection surface (2026-12-30)

The material table previously renewed a record even when the incoming
surface had zero blend weight. A new face ten centimetres behind the old
one in the same 16 cm cell could never replace it. Every new observation
kept the old stamp fresh, while the reflected ray rejected the old plane.
The same happened with opposed normals.

On zero contribution, release the atomic claim with its previous stamp
and leave the payload intact. A compatible sample can still refresh it.
If none arrives, the normal 480-tick lifetime allows replacement. This
does not evict a compatible face simply because a second face shares
the cell. The 16-tick collision policy for different keys is unchanged.

`water_detail_test` now runs the actual update and material lookup in
separate GPU dispatches for 512 successive ticks crossing stamp wrap.
Check age, trust and shaded red/blue diffuse values each tick. Cover a
stable face, a displaced plane, an opposite normal, alternating faces,
a different key at the same address, the legacy blend, a genuine refresh
at tick 16 and 64 writers competing for the replacement. The old policy
failed 2,299 of 4,096 checks, including intermediate ages. The new
surface takes over at tick 480, or 496 after the genuine refresh.
This reproduces a cache error independently of the frequency of mesh
changes on a particular route.

For a short motion check use the analysis Python and a fresh directory:

```
python tools/measurements/water_motion.py FOLDER --stability compact --replay --addon BUILD
```

Omit both replay options to analyse an existing folder. Capture the
river turn in RT, PT with live learning, PT after suspending learning
and the material support view. The frozen take learns while settling.
Each turn records 96 samples at two-present intervals. Compare within
that cadence only. The support picture is diagnostic.

The GPU test passed all 4,096 checks after the change. In the river
replay the tracked cliff spanned 34–35 samples before and 32 after.
For the compact test also interpolate mean log brightness at rock
positions 640–1160 in 20-pixel increments. Reject gaps over 20 pixels.
The following are the largest absolute cliff changes in stops.

| Take | Per sample before / after | Per 20 pixels before / after |
|---|---:|---:|
| RT | .049 / .050 | .040 / .044 |
| PT live | .033 / .037 | .037 / .036 |
| PT frozen | .046 / .083 | .042 / .057 |
| Support | .049 / .036 | .048 / .029 |

Local runs `river-before-expiry` (8772fcdcba0a2486) and `river-expiry`
(ea68399d7d5c0fb0). The live PT cliff remained close. The frozen
diagnostic had a larger jump after sample 52 in the second run.
Inspect that separately with repeated turns, as the wave phase and
camera speed differ. The live films do not establish a visual improvement
or show how often a conflicting surface replaces an old one.

## Water reflection stability (2026-12-29)

Private add-on aa745b9fbbf49dea. The old coverage film (water-finish/support,
frames 110–112) lost much of the reflected cliff together. A 480-tick lock
on competing cells still lost 1.104 stops in the coverage display and
made the worst PT rock step .127 stops (water-stable). Do not ship that trial.

The mesh number comes from the active geometry allocation (capture_scene.cpp).
Use the same 16 cm world cell through geometry rebuilds, with a local plane
offset in the four unused bits and the existing normal test. Fade the sample
from 3 to 7 cm off that plane. Retain the static scene and record validity
checks. Protect against most slot collisions for just 16 ticks using an
8-bit fingerprint in the timestamp. Always check the full spatial tag when
reading. Blend compatible samples at up to 1/16 per update. Thin, similarly
oriented surfaces close together within a cell can still share detail.

Run the analysis Python with `tools/measurements/water_motion.py FOLDER --stability a --replay`,
then b in another folder. Omit --replay to score water-plane (a) and
water-plane-b (b). The first longer recording stopped on a slow disk after
the complete a takes. Discard the interrupted step. Each batch tracks its
own starting frame. The rock interior spans 100–102 and 82–84 frames
respectively. Compare within a batch as the turn timing and waves change.

Largest absolute step of tracked mean log brightness in stops, 4K HDR.
The mesh control uses the earlier keying and blend policy in the new build.

| Reflection | Rock interior A/B | Rock edge A/B | Left cliff A/B |
| --- | ---: | ---: | ---: |
| PT mesh | .044 / .034 | .025 / .038 | .044 / .027 |
| PT surface | .038 / .033 | .028 / .030 | .032 / .031 |
| PT surface frozen | .027 / .029 | .024 / .031 | .031 / .035 |
| RT surface | .051 / .030 | .028 / .027 | .030 / .024 |
| PT projection | — / .034 | — / .045 | — / .030 |

The last RT take in B measured .036 / .028 / .021. The live PT cliff
95th percentile was .022 in both batches, against .036 and .022 for mesh.
The frozen advantage was smaller than in the first preview. The individual
edge and cliff comparisons do not all favour the new method.

Use --stability coverage for a short diagnostic pair. Only completed turns
from water-coverage qualified. The drive stalled on further repeats.
At every second present, oldcoverage0 cliff brightness fell from 125 to
84 nits between samples 48 and 50. At the matched camera positions on
support0 (47 and 49) it went from 114 to 113. The biggest single sample
steps were .295 and .054 stops. The visualisation marks accepted material
through the water shader. This is neither a coverage percentage nor a
measure of the normally lit picture. The full-rate diagnostic passes
in A and B saw no comparable drop in either method. Mesh changes remain
a plausible explanation, not an observed record ID trace.

## Water material reuse (2026-12-29)

Local add-on 5613f030926770c7. Run `tools/measurements/water_motion.py FOLDER --materials --replay`
with the analysis Python. Omit --replay to score captures/water-finish.
The order is RT, plain PT, PT with materials, frozen after warmup, coverage,
the previous depth-filtered projection, PT with materials, plain PT, RT.
Capture overrides have changed since the earlier films. Use the corresponding
commit for historical experiments.

Largest absolute steps of tracked mean log brightness (stops), same 4K HDR
route and patches as below. Wave phase varies between turns.

| Reflection | Rock interior | Rock edge | Left cliff |
| --- | ---: | ---: | ---: |
| PT plain hits | .080 / .063 | .072 / .052 | .081 / .051 |
| PT live materials | .053 / .032 | .033 / .025 | .064 / .067 |
| PT frozen | .028 | .022 | .023 |
| PT previous projection | .026 | .024 | .031 |
| RT live materials | .034 / .033 | .023 / .028 | .049 / .027 |

The texture survives freezing. Both live passes beat plain hits on the rock,
but neither matches the projected control on the cliff. Freeze and projection
each have only one take. Repeat both, log slot replacement and coverage at
the tracked patches, then isolate update churn from newly visible faces.
Avoid turning up temporal filtering on the whole reflection.

Timing in captures/water-cost uses the same river save, turn(-10,70), uncapped
with fixed 2x frame generation. Alternate previous projection (40960) and live
materials (0) in AABABB order for RT then PT. Allow 590 presents per step.
Use step_costs.py with ReShade.log, --presentmon presentmon.csv and --settle 1.6.
Mean present intervals over three runs each went from 8.669 to 8.729 ms RT
and 8.637 to 8.666 ms PT. Differences are close to repeat variation.
Both paths allocate the 32 MiB table. This measures whole-frame pacing.

Costa del Sol, captures/water-final-coast, PT, costa_promenade. Start at
turn(-12,100), record 146 frames after 285 presents each. Turn(2,86)
three times, returning between takes. Use live, coverage (49152), live.
Return again and strafe right for 740 ms past the palm. At rest compare
black reflection (24576) with live, crop (2100,425)-(3520,1040).
Submerged ledges are visible with the reflection removed and the near
one still shows through with it restored. The material pass changes no
transmission or refraction parameters. See transmission.png and panels.png.

Open sea from the deck (local ship-path and ship-swell, earlier prototype)
mostly reflected sky. A twelve-wave trial added fine ripples, with no clear
stability gain across phases. Both water shaders also occur away from the
ship. Keep that experiment out until there is a reliable ocean discriminator.

## Mirror rays on water (2026-12-29)

Use `tools/measurements/water_motion.py FOLDER --optics --replay` with the analysis Python.
Omit --replay for existing films. For the previous build use --preview on
captures/trace-preview. Compare the same tracked outcrop and a patch on
the cliff reflection to its left. The latter spans 178 by 86 output pixels
and moves with the rock. These are camera turns with different waves and
slightly different frame counts, not matched instants.

Largest absolute steps of mean log brightness (stops), 4K HDR, local
captures/water-optics, add-on aca6f5bb14504c73. The edge column only
has 18–20 frames per new take.

| Reflection | Rock interior | Rock edge | Left cliff |
| --- | ---: | ---: | ---: |
| PT previous preview | .117 | .086 | .125 |
| PT mirror direction, no projection | .057 | .067 | .079 |
| PT mirror direction, nearest detail | .030 / .027 | .026 / .037 | .021 / .024 |
| PT filtered | .029 / .029 | .058 / .039 | .026 / .022 |
| RT filtered | .041 / .034 | .033 / .025 | .033 / .032 |

The corrected angle shortens the stretched image. A flat normal alone
still showed broad moving facets. The coverage and reflection-off passes
in captures/water-mirror measured .014 and .021 on the interior. The dark
water still showed the submerged rock. The lighting on the ray hits
contributed the larger swings. Use only the controls from that trial,
its detail selector compared the full frame word against the test index.
The final shader masks out the unrelated bits.

Depth-checked detail made the largest difference. The four-tap filter
allows continuous subpixel movement without mixing across an occluder.
It did not beat nearest sampling on every measure. The edge remains
sensitive to the transition to coarser traced shading. See grid675.png
and comparison.mp4. The synthetic water test includes a hot foreground
and background in one footprint. For Costa see captures/water-coast,
transmission.png, with filter, 24576 and 16384 on costa_promenade after
the same turn as the Costa trial below. The still camera captures the
shallow shore, refracted cliffs and deep water. Do not use the three
takes named pan, accept and pan2 there to judge camera motion. The turn
completed in the settling period.

Use captures/water-palm for camera motion. From the same Costa view
record 146 presents per take at (2100,425)–(3520,1040) after a separate
two-frame hold step with 285 presents to settle. Wait for the next take
(settle 2), then 0.1 s, turn(2,86). Reverse during each subsequent hold.
PT, then 16384, then PT. For the fourth take hold D for 0.74 s in place
of the turn. The foreground trunk clears the islet, and the side step
takes another trunk across the water. See panels.png and comparison.mp4.
There was no obvious streak from the trunk in the checked frames. This
does not exclude loss of detail on hidden surfaces or thin occluders.

## Water without screen reflections (2026-12-29, historical preview 50990ee)

At 50990ee run `tools/measurements/water_motion.py FOLDER --preview --replay` with the analysis Python.
Omit --replay to remeasure. The 4K river crop follows the same outcrop as
below. Each turn starts after 340 presents and records 244 frames, dynamic
frame generation off, frame limit off. In captures/trace-preview with add-on
9b19282ec614e117 the largest changes in mean log brightness were

| Water reflection | Interior (stops) | Edge (stops) |
| --- | ---: | ---: |
| RT, 0.1.3 behaviour | 0.031 | 0.038 |
| RT, no screen colour | 0.074 | 0.064 |
| PT, 0.1.3 behaviour | 0.035 | 0.036 |
| PT, no screen colour | 0.117 | 0.086 |
| PT, projected detail only on depth matches | 0.030 | 0.037 |
| PT, no screen colour, repeat | 0.088 | 0.076 |

Dropping SSR on misses alone preserved the detail and stability here.
Dropping projection on hits too left flatter facets and larger steps. In
earlier trials an eight-probe blend and a second ray for local occlusion
didn't reliably recover them. At Costa the environment capture kept cloud
patterns that a sky estimate lost. The preview uses the original hit
lighting with no projection, and the capture on misses. An invalid trace
keeps the original water shader in control. Its inline SSR can still run
even when its weight is zero. No performance claim.

The ten synthetic cases include an occluder on each side of the expected
depth, a matching depth with zero screen weight, a miss and an unavailable
trace. The replay tests camera motion and the screen edge. A foreground
object crossing the same reflected subject still needs a matched replay.

## River in motion through 0.1.3 (historical capture flags)

For current flags see [settings](settings.md). The old comparison below used the opposite meaning of 8192.

Turn left from the Chapter 12 river save. In the 4K crop (3342,943)
to (3693,1138), the small outcrop is visible in the water. The
original ray result lost its silhouette. At each ray hit, project
the 3D intersection back through the View. Reuse light from the
water shader's own scene copy only on a depth match. Fade the
weight toward the edge. On misses keep the original confidence as
well as the colour. Use `capture_test=16384` to see accepted hits
and `8192` for the previous, traced-only hit colour.

For a measure of the large shapes, smooth log2(0.05 + nits) with
a 51 by 51 box on each of five frames and take the standard
deviation over space and time. It measured 0.574, 0.569 and 0.581
stop across game controls. RT increased from 0.511 to 0.607, PT
from 0.525 to 0.610. The median brightness was 15.0 nits in the
first control and 15.3 in both RT and PT. The stronger 63/64
reuse could take RT to 12.3 nits. Keep headroom for the original
traced colour.

Run `tools/measurements/water_motion.py FOLDER --replay` and again with
`--repeat` in a new folder for a second order of comparisons.
Track features on the rock, then sample a 106-pixel-high patch
in its reflection 150 pixels down. Use a fresh process per run,
the same camera turn per take. Capture every mod frame and every
other control frame to get similar steps along the turn. The
largest step in mean log brightness on the interior was
0.037–0.045 stop for game controls, 0.155–0.258 for the old hits
and 0.045–0.060 for RT and PT with depth matching, including both
Quality runs. In the short section at the edge, the largest change
was 0.072 stop with the new hits and 0.071 in the controls. This
includes waves, movement between frames and tracking errors.

The synthetic `water_detail_test` uses a real graphics pipeline
with the patched shader. It checks 16,384 pixels including nearer
and farther occluders, a projection behind the camera, off-screen
hits and a miss. The maximum component error in the validation
run was 0.000034.

## Leaf shadows after loading

At Costa del Sol, turn toward the promenade with the scooters and
a planter behind the benches. Stand still. With only the sun shadow
enabled, a dark patch covered light that came through the palm.
Isolating triangles by their actual mask records in a diagnostic
build showed that masked surfaces alone could account for all
1,374 of the selected dark pixels. Solid surfaces alone left
them sunlit. Forcing every leaf opaque made little difference.
A centre ray with only the nearest blocker contributing showed a
mask width of at most 64 on 98% of 42,923 shadowed samples.

In a capture of this view, prepass 3848 used a 2,048-square BC4
palm texture for material 6 on group `a5196a80fd778f3e`. The
game starts with a coarse mip. With the cache watching for
improvements, the same material first supplied a 64-square mask,
then a 512-square one 19 frames later. It was the dominant nearest
blocker on 34,995 of 41,354 samples. A fresh test without any
instrumentation confirmed the change in both modes.

Compare 4K crops from (872,591) to (1366,1060). Match the game end
controls by SIFT and a homography. Here 171 inliers gave a median
residual of 0.76 pixel. Keep pixels with a range across the six
controls below 12% of the median. For lost sun, take stable pixels
over 82 nits where the earlier shadow-only result was under 45%
of the control and the repeated RT and PT results under 50%.
For shade, take stable pixels at 14–25 nits with the early
shadow-only result under 27 nits.

| Median nits | Game | Earlier RT | RT | RT Quality | Earlier PT | PT | PT Quality |
|---|---:|---:|---:|---:|---:|---:|---:|
| Lost sun, 949 pixels | 107.8 | 26.7 | 100.4 | 101.7 | 25.6 | 99.7 | 100.5 |
| Shade, 18,415 pixels | 20.1 | 20.8 | 21.9 | 22.0 | 20.0 | 21.5 | 21.5 |

The test selects a known error. It does not estimate the average
change over the picture. Wind, the moving shop staff and a slightly
different heading also limit the match. In the new promenade run
20,021 tiles met the whole-view stability checks. Their median
changes were +0.026 stop in RT and +0.008 in PT.

The allocator used to require 64 contiguous mask slots for every
update, even to cache one leaf. On a fresh Costa del Sol chain,
18 of 256 slots were occupied yet an entire group of five masks
was missing after 100 frames. Using the largest remaining span up
to 64 captured all 23 masks. The other 14 materials were opaque.
`masks_test` also forces the last free slot alone, rejects a request
beyond the pool, verifies that the other slots are untouched, and
retries the rest in a full span. Replaying six chains from Kalm
and Costa del Sol refined 53 materials, with 52 previous cutout
slots protected until mesh records could be refreshed.

On two Chapter 12 flights the earlier allocator logged 8 RT and
14 PT skipped requests in the mask pool. Repeating with short
allocations used 46 and 6 short rounds respectively, no skips.
The albedo pool uses the same allocation rule and had room for
all the full spans. Check the lines beginning `Masks this window`
and `Albedo this window` in ReShade.log.

## Chapter 12 flight

Keep the save, add-ons, view and camera sequence fixed. The game
control retains RR. Run `tools/cabin_sweep.py` from the project root
as in [the capture instructions](../../tools/README.md). On compact
recordings, use `--compare GAME_FOLDER --match` to match each of 38 non-distant patches by normalized
correlation over log2 luminance with a 0.35 nit offset. Search within
0.14 s and 16 pixels of the control patch at 960×540. Keep correlation
above 0.86, penalizing a second of displacement by 0.09 when selecting
the closest match. Poses and eye direction vary.

The upper arm stays in view as the camera turns in cut 16.
Measure the median ratio of the 90th to the 10th percentile
on the tattoo across the shot. It was 3.90 in the control,
3.59 and 3.60 in RT, 3.63 and 3.60 in PT. This is one place to
look for excess reflected light. Check the same effect in the
pullback and in another location before changing the material.

Use `tools/cabin_motion.py` to check cut 20 at 4K. Count pulses on the torso
against immediate neighbours, then highlights over 100 nits during
the turn. The last two columns are the cheek at +1.8 s, over the
nearest three frames. The torso control samples every third
present and the traced recordings every present. The later wrist
and belt crops use every fifth and every second respectively.

| Cut 20 | Pulse sites / frames | Wrist | Belt | Nits | Blue/red |
|---|---:|---:|---:|---:|---:|
| Game | 3 / 34 | 374 | 1 | 4.20 | 0.78 |
| RT Performance | 0 / 50 | 350 | 0 | 3.64 | 0.84 |
| RT Quality | 0 / 40 | 342 | 1 | 3.61 | 0.85 |
| PT Performance | 2 / 48 | 359 | 0 | 3.91 | 0.84 |
| PT Quality | 0 / 42 | 352 | 0 | 3.63 | 0.86 |

The timing and evidence differ between these tests. A small
darkening and cooler colour remain on this cheek. The PT Quality
forehead was 4.56 nits, close to the 4.52 control. A tally of
rare sites on moving skin cannot establish a flicker rate.

Two every-present Performance recordings through cuts 14–26 found
no broad flashes on 2,149 RT or 2,248 PT frames. A single failed
depth judgement at cut 7 in each flight returned the game lighting.
The other rejected judgements were at startup. On reaching the river
after the cabin, both runs logged 19,189 entries for the streaming
group, 1,080,562 triangles, zero stale, 63 of 63 prefab structures.
The final decode was request 0 of 1. RT also captured a heavier cut
of 1,668,683 triangles at slot 1 of 2. Neither flight hit 32 requests.
Keep the full dispatch check in the GPU survey test and use
`--full-batch` to demand that specific condition on a flight.

### First frame after a camera cut

The first pulse check above compares a frame with samples on both
sides in the same shot. It cannot see a flash at the very start.
A second check in `cabin_sweep.py` found five such jumps in PT over
the longer recording of cuts 4–26. In shot 21 the previous four lamps
were still illuminating the foreground for one frame when the game
turned on the next five. The first frame was 1.061 stops brighter
than the next. RT showed no comparable step.

At a cut, drop an in-view lamp the game has stopped drawing. Keep the
one-frame grace period for ordinary motion, keep off-screen lamps for
bounce light and reflections, and continue tracking emissive meshes.
The `lighting_profile_test` checks the in-view and off-screen cases,
ordinary motion and the indices of lights after the list changes.
`lamps_test` covers moving and stationary emissive props.

A new run covered 5,959 consecutive PT frames. The first-frame step
in shot 21 was −0.002 stops. All 18 measurable cuts stayed below
0.04 stops in either direction. The five other shots did not have
enough light or timing coverage for this test. Scene fit rejected
34 of 6,635 judgements at startup and during the black transition.
At the river all 63 prefab structures were ready.

## Native composite

Replay each ambient capture with
`RayTracing/tools/rdc/replay_ambient.py DUMP --gbv`.
Kalm, the ship, the mine carts and bridge, the river, Costa del Sol, the
cabin and the airstrip each have 2,073,600 pixels. With the game's own
irradiance the patched composite gives the original output at every pixel.
With ours (marked by its alpha of 2) it takes the irradiance times the shade
the game gives for the AO painted on the surface, without the screen's. That
includes the light it puts back for the bounces in a crease. The rest of the
shader stays as it is. This checks placement and
arithmetic. The live tests above are needed to judge the choice of light.

`RayTracing/tools/rdc/ambient_look.py FOLDER SCENE OUT.png` looks at
the ambient light alone, without the game. It lights a saved frame (`kalm`, `ship`,
`street` or `face`, the cabin of Chapter 12) with the player's own passes, runs
the patched composite on it (`composite_test --shown`) and writes the game's
picture beside ours. It prints our light over the game's for skin, hair and
cloth, and how much of the skin is burnt out in each picture. After a change to
a shader, build the tests and add `--again`. `--option` passes the tests' own,
for other strengths: `--lamp-lift`, `--day-raise`, `--fill`. And
`--option=--more-lamps=FILE` sets a fire beside somebody: a line each with its
place, its reach, its colour and the size of its source (`probes_test.cpp`).

`RayTracing/tools/rdc/room_view.py` looks at a saved frame's room from any
other camera, by our scene and our light alone. It is for places that a saved
frame does not show, such as the redrawn still of the inn.

`RayTracing/tools/rdc/rr_look.py` puts the saved frames through DLSS Ray
Reconstruction, with the library the game runs, in all four modes, and prints
how much the picture flickers. The camera stands still in them. `--history 8`
has the model forget every 8 frames, which stands for motion.

## Projected lamp light

Kalm has 16 draws with an angular emission texture. They use the
same pixel shader and three different images. Compare each draw
with its own bound texture. Using one image for all of them gives
the wrong reference even for the unshadowed part.

| Room | Textured draws | Images | Game / replay before sun | P99 shader error |
|---|---:|---:|---:|---:|
| Kalm inn | 16 | 3 | 0.9996 | 0.0021% |
| Ship | 12 | 1 | 0.9968 | 0.0184% |

The ratio totals the default material's lamp light. The last
column compares HLSL with a separate CPU evaluation, before the
sun. Rebuilding those lamp contributions from the compact GPU
records differed from sampling each original texture directly by
0.0001% or less of summed light. These checks exclude the shadow
rays. On a live Kalm load, all 16 patterns were read per frame.
The middle 90% of 19,176 stationary tiles changed by −0.034 to
+0.019 stop with PT direct light alone. The later control itself
changed by −0.007 to +0.036 stop.

## Shadow origins and occluders

Use the local lights in the Kalm and ship recordings. The game writes
a filtered attenuation field. Compare a ray to the centre of the
source with that field at its half-visibility threshold. Count a
disagreement in a clean area separately, where the game is fully
lit and no shadow is within six pixels. The counts include the
same receiver more than once if multiple lights reach it.

| Scene and origin | Game dark, ray lit | Ray dark, game lit | Of those, clean area |
|---|---:|---:|---:|
| Kalm previous | 8,577 | 162 | 6 of 21,450 |
| Kalm current | 660 | 150 | 0 of 21,450 |
| Ship previous | 1,309 | 1,027 | 37 of 36,123 |
| Ship current | 774 | 1,229 | 142 of 36,123 |

Changing where the rays stopped had little effect. Reducing the
start offset recovered contact shadows. Launch from 1 mm plus
0.5 mm per metre along the normal and 1 mm toward the lamp. Keep
hair separate. For the soft result, compare tiles using 256 rays
per pixel. The median ratio of game light to traced light changed
from 0.9052 to 0.9785 in Kalm and from 0.9012 to 0.9759 on the ship.
The current absolute differences at the 90th percentile are 7.63%
and 16.29% of unshadowed light across 29 and 9 tiles. Over the entire
view the ship retained 81.34% of its lamp light versus the game's 81.39%.

The ship still fails the old binary shadow agreement test on lamps
18825 and 19030. For diagnosis, reduce the previous bias to a tenth
and use `--detail-lamp`. Of 147 clean-area differences for 18825,
137 hit the same object. The median distance to the occluder was
32.47 cm. One hit was within 1 cm. For 19030 the median was 10.6 cm.
Keep these differences in the test report. Further offset increases
also remove real contact shadows.

### Sunlight

On the street the centre ray and the game's filtered sun disagree
on 34,674 of 645,468 traced shadows. The game has a further 74,168.
Of 751,579 clean lit pixels we shadow 5,900. The street exceeds
the old Kalm limits for all shadows, clean areas and hair (35
pixels out of 3,137). Changing the sun bias to a quarter increased
the clean-area differences to 7,596. Keep the sun bias unchanged.

The ray records (`--compare-only --detail-sun`) put the median
occluder at 213 cm for the clean differences. An awning accounts
for 1,253 of them. The other direction includes light through
foliage on distant rocks. Of 237,104 pixels deep in fully dark
regions, 751 lost the shadow. Adding all 201 shadow draws from
the capture shadowed another 171 pixels, only 26 of them also
in shadow in the game. The coloured pixel comparisons and the
in-game motion tests matter here. A binary mask comparison alone
cannot distinguish missing geometry from extra detail.

## Colour at the ray hit

Replay all opaque batches together. Omitting batches gave the wall
colour to beams and portraits in the inn. The 90th percentile error
against the G-buffer fell from 0.2400 to 0.0275 when the missing
geometry was included. The test compares the largest absolute linear
RGB channel difference at each pixel. It checks the GPU tiles against
an independent CPU decode including BC4 interpolation and BGRA swatches.

| Capture | Tiles | Texels within one code value on the test GPU | Median error | 90th percentile |
| --- | ---: | ---: | ---: | ---: |
| Kalm inn | 65 | 266,240 of 266,240 | 0.0091 | 0.0275 |
| Ship | 112 | 458,752 of 458,752 | 0.0056 | 0.0177 |
| Costa del Sol street | 184 | 753,664 of 753,664 | 0.0149 | 0.0482 |

On the street, another eight materials have uniform white 1×1 base
colour and zero metallic. The test identifies those source textures
explicitly, checks that they use no tile and exercises the renderer's
G-buffer learning path. After 256 samplings, 1,580,390 environment
pixels had tiles, 187,483 used learned colours and none used fallback
grey. Median error on the learned pixels was 0.0454 versus 0.7344
with the white placeholder.

## A softer edge without more rays

The RT Quality shadow pass now pairs opposite points on each light.
For an edge in two poses, `fit_seen_test` measures variance at each
pose separately across 24 frames. Sun visibility went from 0.001900
with one ray to 0.000542 with the pair. Local lights went from 0.002288
to 0.000662. Both beat the expected half variance of two independent
rays. The test also requires partial coverage in the penumbra.

The PT direct pass can select the same lamp twice. Choose the second
point half a turn around the disc when this happens, before testing
the first point's visibility. The preset tests in `direct_light_test`
check the fused player pass against independent lighting over 256
frames, then reset history for 32 more frames. This last step exposes
noise immediately after a cut. Here is the 90th percentile of pixel
standard deviation relative to reference light on those frames.
The limit is 0.50.

| Capture and preset | Independent | Paired | Paired cut light / reference |
| --- | ---: | ---: | ---: |
| Ship Performance | 0.5465 | 0.3432 | 1.0000 |
| Ship Quality | 0.5452 | 0.3425 | 1.0001 |
| Kalm inn Performance | 0.2924 | 0.2358 | 0.9999 |
| Kalm inn Quality | 0.2914 | 0.2350 | 0.9999 |

No invalid samples. With the same input frame and seed, changing
the preset changed 7,506 pixels on the ship and 202 in the inn.

## Replaying the December 23 captures

The local input folder is `captures/guided-rt`. It contains exports
from private captures. Keep both the original captures and the input
folders local. Neither is part of the package. The event tables in
`RayTracing/tools/rdc/replay_capture_set.py` describe this set only.

| Name | Scene | Frame |
| --- | --- | ---: |
| kalm | Inn | 33127 |
| ship | Passenger ship | 11187 |
| carts | Mythril Mine carts | 12266 |
| bridge | Mine bridge | 17052 |
| river | Chapter 12 river | 14569 |
| street | Costa del Sol promenade | 19959 |

From the repository root, use the analysis Python with the game and
RenderDoc closed. Build the offline executables first. The runner lists
each independent case with `--list` and accepts filters such as
`--only "ship.*" "kalm.player"`. Give each run a fresh log folder.

```powershell
.\RayTracing\build.ps1 -Log build\compile.log
python RayTracing/tools/rdc/replay_capture_set.py captures/guided-rt --log RayTracing/build/dec23
```

### Archived regression counterparts

To exercise paths for which the older frame exports are missing, run this separate selection
from the repository root with the same prerequisites and an empty output folder.

```powershell
python RayTracing/tools/rdc/replay_capture_set.py captures/guided-rt --archive-replays --log RayTracing/build/archive-check
```

Use `--list` to inspect the selection without running it. The historical mapping lives only
in the replay tool. The [regular suite](../tools/gpu_cases.txt) contains current tests only.
The 23 replay commands
exercise 26 paths because Kalm streaming checks cut, decode and ray tracing together, and the
ship lamp comparison runs both the shader and independent CPU reference. Each command
must succeed. `results.json` reports execution and timing. `archive.json` maps each older case
to its counterpart and exit code. Null entries identify gaps. Retain the per-case logs with both
reports. The newer scenes have different pixels and cannot replace the original baselines.

| Missing counterpart | Evidence still needed |
|---|---|
| `pt_lamps` | A lamp-lit deck capture with measured sky and independently calibrated diffuse thresholds |
| `keep` | A capture with matching survey, depth, view and actor draws for the keep test |

Batch direct-light checks use `--temporary-planes`. The shader and CPU comparison share
a temporary folder under the log directory. Completion or failure removes the planes.
Run `replay_scene.py` without that flag to retain them for inspection.

Only a complete selection writes `archive.json`. Use `--only` for diagnosis. The street sun
case runs the shadow comparison with off-screen casters. It does not exercise the original
Kalm frame scheduling sequence. The Kalm inn export has no fully lit pixels in the sun
reference, so the runner rejects it before launching the sun comparison.

For the experimental probe checks run `--probe-diagnostics` in place of `--archive-replays`
with a new log folder. This compares Kalm and the street with the original 256-update
warm-up and repeats the street check with 1,024 full updates for the hysteresis experiment.
An additional control (`--only street.probes_fp32` under `--probe-diagnostics`) keeps
the fixed reference's running mean in 32-bit floats in the otherwise unused adaptive
storage. Only this test loads the alternate blend shader. Shading and indirect bounces
still use the packed map. Compare to `--only street.probes` with the same warm-up.
All thresholds stay fixed. Scene-dependent failures here require investigation before they
can be attributed to a code change.

#### First comparison on the local exports

Across the initial run and targeted shadow reruns, 20 of the 23 selected commands passed.
These runs exercise historical assertions on different scenes. They establish current failures
on those inputs but cannot establish when a difference was introduced.

- `street.probes` measured 1.30% median change in converged light against the fixed
  hysteresis method (limit 1%). With 1,024 updates this was 1.31%. The separate Kalm
  diagnostic also missed reference, scroll and drift checks.
- `street.sun_shadow` reported 106,241 mask cells different from the decoded reference
  and 34,507 false shadows among 644,870 shadowed pixels. Check the mask inputs and
  caster lists before attributing a difference to the lighting shader.
- `ship.local_shadow` found 1,229 pixels lit in the game among 6,831 shadowed pixels.
  Inspect the light uniforms for draws 18825 and 19030 against the original capture.

The three cases still return failure. The regular required suite and its saved baselines
are independent of this comparison.

#### Street and ship follow-up

At 256 updates the median difference over 483 street tiles was +1.30% with the
historical fixed reference and −0.03% with full-precision fixed history. Repeated
packing of the fixed history explains most of the discrepancy on this export.
Disabling the bright-jump clamp alone left +1.30%. This control does not resolve
the separate Kalm results or change the default test.

Use the archive commands above with `--only street.sun_shadow ship.local_shadow`.
To inspect individual hits, repeat the logged `replay_scene.py` commands with fresh
log folders and `--detail-sun` or `--detail-lamp 18825` respectively. For the offset
control add `--offset-scale 2` to each. Keep GPU validation on.

Several characters in the street export share a mesh section and have different mask
textures. Keying skinned masks by source texture view and section took the cell mismatch
count to zero out of 12,828,592. Geometry remains shared. Neither shadow total changed.
The Primitive buffer identifies a character within a frame, but rotates across frames.
Using it in the persistent mask cache exhausted the pool in the Chapter 12 flight.
The live session check rejects draws left opaque for lack of mask space. Without
the descriptor mirror, the cache falls back to section sharing.

In two whole Chapter 12 PT flight sessions (28 log windows each), the Primitive
key left 169,563 draws opaque for lack of room. The source view key left zero
and reduced mask copies from 8,874 to 621. The latter run supplied all 3,600
sampled reconstruction guides. These are runtime counts, not an image comparison.

| Game-lit pixels among ray-traced shadows | Default | Double non-hair offset |
|---|---:|---:|
| Street sun | 34,507 / 644,870 | 30,795 / 630,416 |
| Street, newly shadowed by shadow-pass casters | 473 / 500 | 336 / 364 |
| Ship, all ten lamps | 1,229 / 6,831 | 1,166 / 6,650 |
| Ship, 18825 | 523 / 997 | 477 / 958 |
| Ship, 19030 | 364 / 676 | 372 / 660 |

For the first ray only, compare hit instance IDs to the environment count in the
detail header where the game's attenuation byte is at least 128 (sun channel 2,
lamp channel 0). Environment instances account for 27,440 of 34,131 street hits
and 493 of 513 hits under lamp 18825. Of the latter, 387 hit instances 46 and
157. These IDs apply only to this replay. Trace those instances back to the game's
caster list before changing offsets. First hits precede the final visibility decision,
so their counts differ from the table.

### Full capture set

The suite uses up to four workers by default. GPU cases run with validation. The two `direct_hlsl` cases write
new lamp and sun planes with the captured lamp textures, then check
them against the NumPy implementation. The eight `ambient` cases test
native diffuse and specular composition. `player` checks input coverage
and diffuse bounds on the selected character and scenery kernels.
`kalm.cuts` cuts to the inn's view again and again and holds the
light on people and doors in the second after against their settled
light (`tests/probes_player_cuts_test.cpp`).
`face.own_rays` and `street.own_rays` light the cabin and the street as
the build does. They compare it with each hit's own rays on what moves
and the historical shared rays on scenery
(`tests/probes_player_arms_test.cpp`). The cabin's takes 128 frames,
for few of its rays find the sun, and no GPU-based validation, which
`face.player` has.
These cases supplement the original offline suite. They cannot recover
the exact frames that were lost on December 14.

For rare changes on the inn door or the people in front of it, repeat just the
path-traced cut to another place. A 64-cut recording takes about three minutes
and 266 MB on the test PC. Keep the first as a control. Repeat with the same
build, then with the change, using fresh log folders. For a second series add
`--cut-seed 1000003` to both builds.

```powershell
$root = 'RayTracing/build'
python RayTracing/tools/rdc/replay_capture_set.py captures/guided-rt --place-cuts 64 --log "$root/before"
python RayTracing/tools/rdc/replay_capture_set.py captures/guided-rt --place-cuts 64 --log "$root/after"
python RayTracing/tools/cut_light.py "$root/before/kalm.cuts/player_cuts.bin" `
    "$root/after/kalm.cuts/player_cuts.bin" --csv "$root/cuts.csv"
```

The recording holds the light in nits before reconstruction, one 32 × 32 pixel
tile at a time. It includes six uncut blocks after 512 settling frames and
60 frames per cut. The first file selects the same steady tiles for all builds.
Each tile is divided by its own run's uncut mean. Read **spread** for variation
between cuts and **bias** for how far the mean across cuts lies from that uncut
control. Both are RMS fractions across the tiles. Check the total light and
the settled means too. A tile with little frame-to-frame movement can still
settle differently at a different seed. Thresholds count cuts with any such
tile in the window average. The CSV uses one-based cuts and zero-based tile
coordinates and frames. The ordinary `kalm.cuts` gate still exercises all four
kinds of cut.

Use `--lamp-cuts 64` in place of `--place-cuts 64` to stay in the same room.
Both repeat the same path-traced view with all the supplied lamps marked as
changed on each cut. The first keeps the existing probes and their daylight.
The second moves the probe grid away and back first. To isolate the artificial
light use `--night-cuts 64`, which runs the same lamp test without daylight.
These tests keep the camera and lamp list fixed. The reader checks the kind
of cut. Keep the command and capture set with the file to check the actual
lamps and scene.

To test how quickly the old light goes away, run the following commands from
the repository root. A switch count is the number of **pairs** of 60-frame
shots. This takes about three minutes for 24 pairs on the test PC.

```powershell
$root = 'RayTracing/build/switch'
python RayTracing/tools/rdc/replay_capture_set.py captures/guided-rt --switch-cuts 24 --cut-seed 0 --log $root
python RayTracing/tools/cut_light.py --switches "$root/kalm.cuts/player_warm_cuts.bin" `
    "$root/kalm.cuts/player_blue_cuts.bin"
```

The view and fixtures stay put. Each lamp's linear RGB alternates between
(Y, Y, 0) and (0, 0, 4Y) for its original luminance Y, without daylight.
Each change goes through the player's kept lamp list, affected volume and
extra probe updates. Each reference starts with a fresh probe grid and bounce
cache and settles for 640 frames to let the lamp marks expire. The replay
then keeps history across all switches, starting with blue to warm. These
are synthetic spectra on captured geometry.

The reader uses the tiles steady in both controls of the first run. It rejects
a control if the inactive channels still have over 0.1% of their active light
on any of these tiles. It measures the light in each channel group relative
to that group's own settled level on the same tile. The old light includes
any background in those channels.
It reports the RMS deviation of the new light from 100% and counts cuts
with a tile outside 80–125% of the new light or over 5% of the old light.
Each window averages the frames on each tile before the test. The separate
peak reports the worst residual in any single frame. Append another
warm and blue file in the same order to compare builds at the same seed.
Use `--pairs` on one direction at a time for comparisons across seeds. Its
per-frame RMS errors use individual frames relative to the pooled A control.
The extra probe updates end after frame 15. The steps include the change
from frame 0 to 1 and every other step inside a shot, even at the boundaries
of the windows in the second table.

Add `--rgb` to the reader to find a flash that leaves brightness unchanged.
CUT2 stores four doubles per tile (luminance, red, green, blue). The reader
checks the luminance against the channels and still accepts CUT1 for brightness
comparisons of changes of place. It averages each channel over the window,
then reports how much its share of the sum of the three changed from the
uncut mean, in percentage points. A uniform change in exposure leaves these
shares unchanged. The report gives the 95th percentile over tiles and cuts,
the largest shift, the signed change of that channel and the brightness ratio
at the same tile. The five-point count flags cuts to inspect. Black has no
channel shares and counts separately. Use the full-resolution recording
to judge the result after reconstruction.

For a comparison across seeds, use `cut_light.py --pairs A0 B0 A1 B1` where
each argument is a path to a recording. A and B must have the same seed
within each pair, with a different seed per pair. Use the same cut count.
Add `--box 32 0 60 14` to isolate the door area. The upper bounds are exclusive.

Here both builds use the mean of **A**'s uncut controls as the scale, on tiles
steady in every A run. Spread measures variation across cuts within each seed.
Steps measure RMS change between consecutive frames in each window. Read the
fraction of cut and tile combinations outside the bounds, then the number
of cuts with at least one such tile.
The 95% interval for the spread ratio resamples whole cuts in pairs 4,096
times within each seed. It holds the controls fixed and treats the cuts as
independent. A single scene says little about other rooms.

For kernel timings only, add `--player-profile` to the capture set
command. It runs only the four `player` scenes, using the same materials
and geometry without GPU validation. The timestamps separate path
tracing's direct light, the cache update, base sampling, character
and glossy work, and our part at the composite. `face.player` is the
Chapter 12 cabin, a moving set with six faces close up and the dearest
view we know. `--update-profile N` (`probes_test`) times the probes'
update alone, N times: its rays, their blend and the rooms' cells.
To try other code for these passes without a build of each, write the
edits down as `tools/shader_variants.py` takes them and run
`tools/time_variants.py`: the build and the variants by turns in one
process, their times or with `--light` their light, in ray tracing's
Performance or in what `--form` names (`pt`, `ptq`, `rt`, `rtq`). A variant that names
no `passes` has only three compiled from its edits (scenery in pairs,
characters, the moving cells). The probes, the reflections and scenery
with a ray a pixel stay the build's until they are named. `pass_edits`
gives one pass edits of its own.
The glossy, the characters' and the lamps' passes run side by side and
hide each other's cost: what one costs shows with the others on their
old code. And time a change of the characters' pass even if it takes
work away: the driver can make another program of it. With both halves
of one loaded word kept across its rays the pass took 1.2 ms more in the
cabin, by the same compiled shader but for that load (2026-12-28). Read
at the start and again at the end the word costs nothing.
Discard 32 frames and take the median of eight 12-frame averages. Each
column has its own median. Use unfilmed game sessions for player frame rates.

For noise, run the same command with `--player-noise` and a fresh log
folder. Check `<scene>.player/player.txt`. After a 32-frame warmup, take
32 new diffuse outputs at the same camera position. Measure the change
in luminance as a fraction of that pixel's bake, before reconstruction.
Skip invalid and unlit pixels. Compare the temporal variance of pixels,
8 by 4 blocks and 16 by 16 tiles. The reported block ratio is the
square root of the sum of the block sums' variances divided by the sum
of the individual pixel variances. Independent noise gives about 1.
Pixels that vary together can have the same individual noise level
but look much worse in a large patch of the picture. The same numbers
come for skin, eyes, hair, fur and the rest, also of the means of eight
frames in a row: noise that stays from frame to frame hardly shrinks
there, and Ray Reconstruction shows it. For these
static views, flag a ratio above 1.15 at either scale (1.63 for ray
tracing's Performance, where two pixels share a ray). Real moving
cameras need a separate comparison after reconstruction.

## Smaller cards

`RayTracing/tests/vram_hog.cpp` (`vram_hog MIB SECONDS`, built with the offline
tests) holds video memory at the highest priority, copies about in it and ends
by itself: the game beside it has what a smaller card has. `SoupMB` and
`BlasMB` in the INI set our scene's memory (0: by the card's). Read what was
left out for room with `tools/measurements/scene_log.py`.

## A frame of a place behind menus

`tools/rdc_scripts/rdc_place.py FOLDER --save build/test_saves/cleared_ship.sav` runs the
game under RenderDoc and takes the steps of `tools/drive.py send`, so that a
chapter's opening can be reached and a frame captured with `frame=1`. Then
export what a test needs (`RayTracing/tools/rdc/`).

## Recovery when Ray Reconstruction stops

At Kalm with PT selected, start with `RayReconstruction=0` in
`[NpcMotion]`. The lighting component leaves its rendering callbacks
and hotkey inactive for that session. Check for the game lighting label with no hotkey
hint and no lighting passes in the log. F2 must leave it unchanged.
The settings panel can still save choices for another launch.

Repeat with automatic Ray Reconstruction and the development-only
RR switch on F13. Switch RR off and back on, then press F2 twice.
The five recorded states were PT Performance, waiting for RR,
PT Performance, off and PT Performance. The log showed the switch to
game lighting, RR resuming four seconds later and both F2 transitions.
Both sessions ended normally with the original INI and all five save
files intact. The release has no RR switch bound.

Since 2026-12-26 RR follows the lighting (`RayReconstruction=-1`, the
default): F2 gives the game its own lighting and its own DLSS back, and
the next press both of ours. `tools/check_lighting_key.py FOLDER
[--mode default|rt|pt]` starts Kalm, presses F2 four times and reads the
log of each state: every DLSS evaluation by RR and our passes running, or
none of either, our light back within four seconds and no fallback
reported. With `--start-off` the session starts without the lighting,
and RR must not run before the first press. On `cells1` (2026-12-26) a
frame there took 14.0 ms with the default profile, 18 ms with ray tracing
and 7.7 ms with the lighting off. The light was back 0.01 s after the
press; its first start in a session took 2.3 s.

## Character directions

The character shader now evaluates the second coordinate of its Sobol
sequence with five shifts and XORs. This exploits the binary structure
of the direction numbers. It preserves the samples and their order.
The GPU test checks 8,192 inputs against the original loop, including
all 32 basis directions. A separate CPU check agreed on another
1,048,576 indices.

Three alternating repetitions per mode on Kalm, the ship and the street
gave a shorter median character and glossy pass in 23 of 36 paired
comparisons. The differences were small. Kalm saved 0.012–0.024 ms
across the four presets. The street ranged from 0.011 ms saved to
0.013 ms added. These timings cover only the character and glossy pass.

A second experiment grouped ray directions across the wave. It helped
in Kalm but changed sample order. Keep the original order. An attempted
additional comparison in the Chapter 12 cabin had no usable offline
control. RenderDoc replay of shot 24 failed in the NVIDIA driver on both
attempts. The shot 14 recording decoded the lighting buffers, but the
automatic streaming test needed a matching pair of environment groups.
Exclude both from the timing table. Use the in-game cabin recordings
for the appearance of skin and motion.

## Final mode checks

In Kalm, give each of the four ray-traced effects three states (off,
Performance and Quality). This gives 81 distinct combinations. Each
session also includes two controls with the game's lighting and both
path tracing presets. Enable Quality on unchecked effects and change
the remembered RT settings under PT to detect unintended work or
dependence on another setting.

| Session | RT combinations | PT presets | Game controls | Complete log windows | Rendered frames in those windows | RR input checks |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 27 | 2 | 2 | 103 | 6,058 | 7,200 |
| 2 | 27 | 2 | 2 | 101 | 6,033 | 5,400 |
| 3 | 27 | 2 | 2 | 100 | 6,074 | 7,200 |

All three runs passed. These are dispatch counts and reconstruction
checks. The capture steps use reduced resolution for identification.
Use the full-resolution comparisons for appearance. Repeat from the
repository root with a new folder for each part and the game closed.

```powershell
1..3 | ForEach-Object {
    python tools/check_lighting_modes.py "captures/modes-$_" $_ --replay
    if ($LASTEXITCODE) { throw "Lighting check failed in part $_" }
}
```

The legacy December 14 inputs are still missing. In a fresh serial
`tools/run_tests.sh -j1 --gbv` run, seven tests passed. The other 32
depend on missing buffers, textures, shaders, scene lists or reference
data. Three outputs matched the old baseline exactly. Keep the original
baseline. The seven successes were flat table, pass times, frame capture,
sky fitting, water detail, meshlet props and lighting profile. The
separate RR test passed with preset F. The compiled shader check covered
41 shaders with zero double precision instructions.

### Fresh capture replay

All 51 December 23 cases passed on the delivery renderer in 1,034
seconds. This includes both streaming chains, mask coverage, the six
ambient composites, the three player scenes above, the Costa del Sol
GI, reference and reconstruction tests, and both rooms' textured direct
lighting. The ship lamp and outdoor sun visibility comparisons in
[Shadow origins and occluders](#shadow-origins-and-occluders) remain
separate diagnostics. The new checks cannot establish a bit-for-bit
match to the missing scenes.

## Costa water trial (2026-12-29)

Private experiment only. The play profile has RT shadows and AO, no RtReflections.
AtWaterDrawImpl leaves this water to the game. The translucent shader samples
several material maps, traces against hierarchical depth and blends the result
with reflection captures in log space. With reflections enabled, both clones
still use the material normal. A traced miss keeps the game blend.

At the Costa promenade both a96ecf96 (beach dump 14504) and be5a6f09
(river dump 5774) were loaded. Changing just the first was inconclusive.
Changing the second gave visible ripple detail even in the sky reflection.
Do not infer the material from the location. The second shader also serves
the river. The ship deck, moving cameras, nearby water and frame cost remain
untested with this change. Keep 0.1.2 installed.

For a disposable checkout, redirect the output of RayTracing/tools/archive/ocean_trial.py
to a temporary file, then substitute it for RayTracing/src/water/water_patch.cpp
in that checkout only. Build water_patch_test and FF7RebirthModsLighting.
The generator targets one shader hash and the local DXC numbering, unsuitable
for shipping. Check against guided-rt/river-water/eid_5774/shader_Pixel.bin
with DXC validation. The two outputs measured 44836 and 46820 bytes, both
matching the independent patches. The trial applies twelve dispersive waves
to the world normal, filtered by projected phase width, before normalization
in both clones. No displacement or foam. It requires RT reflections or PT.

Local captures under captures/costa-control and captures/costa-cross use
costa_promenade, wait 10 s, water_motion.turn(-12,100), wait 3 s. AO 150 cm,
GI off. Capture 64 frames per step after 180 presents each, 4K HDR crop
(880,480)-(3520,1280), reflections off, on, debug 16384, off, on.
Align the cliff by template matching (+22 px X in the trial). In open water
(3260,664)-(3480,932) the mean absolute difference between adjacent rows
in log2(nits + 0.05) was 0.049/0.045 for the play profile, 0.071/0.064
with reflections and 0.106/0.101 with the trial. No pixel rose half a stop
above both adjacent frames in either reflections pair there. Each take
lasts only about half a second with frame generation. This measures detail,
not overall quality. See comparison.png and motion.mp4 in costa-cross.

## Environment mask coverage (2026-12-29)

Run the analysis Python on `RayTracing/tools/rdc/mask_coverage.py captures/guided-rt/street-masks`
and repeat for `ship-masks`. The companion `test_mask_coverage.py` checks mip selection, sampling
and threshold boundaries. The tool uses the CPU BC4 decoder and compares the full mask at 0.50
with the one-bit ray mask at each original texel centre. Lost and added are fractions of all
sample locations, so a shifted shape counts even if its total area is unchanged. Near50 flags
the six-step uncertainty band used in the GPU mask test.

Of 22 street textures, six used smaller mips and all six gained net area. On tex319532
(2048 square down to 512), coverage went from 44.12% to 47.11%. It lost 0.12 percentage points
and gained 3.11 elsewhere. The 11 ship textures all fit without reduction. Changing the ray
cutoff from 0.50 to the scenery setting of 0.40 would add another 5.13 points on ship tex146625.

Leave the cutoff unchanged pending evidence from actual plant draws. These results measure
texture space across masked materials. They do not identify plants, model the game's filtering
or wind, or tell us how many grass blades are absent from the traced scene. Check visible
geometry, material identity, shadow and ray hits together before attributing a discrepancy.

## Costa palms in wind (2026-12-29)

Stationary gameplay, installed lighting 0.1.2, PT Performance, 4K HDR, DLSS Performance,
game FG at 2x. Leave character settings alone. Use tools/drive.py with costa_promenade,
FrameLimit/DynamicFG=0 and a temporary VegetationAndHairFix/ReloadKey=127 (F16).
Start with `wait=12 face=-32 tilt=10 wait=4 big`. The fixed test held heading -31.0
and pitch 10.1 across all five steps. Separate launches varied by up to 2.6 degrees
in pitch and were excluded. Use the following step with each name in the table.

    film=clean1:96:120:every=3,scale=1,x0=240,y0=0,x1=1680,y1=720

Before stock1, set SceneryThreshold and SceneryDitherStrength in VegetationAndHairFix
with the drive tool's ini steps to 0.50 and 1.00, then press F16 and wait five seconds.
Before clean3 repeat with 0.40 and 0.00. Check both reloads in the log. Score with
`python tools/measurements/vegetation_motion.py captures/veg-fixed --steps clean1 clean2 stock1 stock2 clean3`.

| Step | Frond change p95 | Frond detail median | Crown change p95 | Crown detail median |
|---|---:|---:|---:|---:|
| clean1 | 1.117 | 5.469 | 1.363 | 9.000 |
| clean2 | 1.120 | 5.478 | 1.369 | 8.981 |
| stock1 | 1.484 | 5.323 | 1.699 | 8.881 |
| stock2 | 1.491 | 5.327 | 1.669 | 8.866 |
| clean3 | 1.087 | 5.518 | 1.217 | 9.031 |

Each step covers 2.72 to 2.86 seconds. Change measures fine detail differences after
following motion in 8-bit PQ luma codes. Detail measures contrast against a local mean.
Both regions changed less with the current scenery patch and retained slightly more
contrast. Wind phases differ and the score includes real movement. This single crop
does not establish silhouette accuracy, shadow alignment or stability while travelling.

## Wind and the traced silhouette (2026-12-29)

The Costa palm moves in the game's depth while the ray silhouette barely changes.
This is separate from [how the edges are drawn](#costa-palms-in-wind-2026-12-29).
At native size the strongest stock motion patches in both films show ragged
edges moving against the sky. The clean3 patch in the same area shows distinct,
smoother fronds. Only the peaks and adjacent frames were inspected this way.

**Depth check.** Installed lighting 0.1.2, same PT and 2x FG profile as above,
same route to the fronds. Hold the camera still (heading -32.0, pitch 10.5).
Wait 14 s, freeze the simulation for 16 s, run for 17 s, freeze for 16 s and
resume. Jitter and rendering continue throughout. For the frond box run
`python tools/measurements/vegetation_depth.py captures/veg-depth 65 75 --box 129 9 198 63`.
Use the ranges below from the log. Each covers eleven depth checks roughly a
second apart. Each percentage counts grid positions changing between sky and
a surface over ten consecutive pairs (37,260 comparisons per row).

| Check numbers | Simulation | Game depth | Ray depth |
|---|---|---:|---:|
| 65–75 | Live | 12.43% | 2.31% |
| 85–95 | Held | 2.47% | 2.13% |
| 108–118 | Live | 8.74% | 1.86% |
| 130–140 | Held | 1.31% | 1.32% |

Every masked ray hit in these boxes had a caster within 1% along the camera ray.
This checks presence, not where its sun shadow fell. The raw ray can also see
back faces. Compare the two held poses before treating a residual as noise.

**Source of the motion.** The environment path in game_survey.hlsl and
group_instances.hlsl decodes the rest mesh and places it rigidly. The game's
deforming mesh shader also reads EnvironmentTime, primitive records, deformation
indices and animation data. For the [earlier Costa palm](#leaf-shadows-after-loading),
run the analysis Python on `RayTracing/tools/rdc/foliage_offsets.py
captures/guided-rt/street-groups/eid_3848`. Group a5196a80fd778f3e, prefab 3,
material 6 references 6,708 distinct vertices. Of these, 1,436 have direct
animation indices. Its 12 frames advance at 2.997 per second. Over one second
from the captured time the median offset change among indexed vertices was
2.59 cm, the 95th percentile 24.16 cm and the maximum 59.17 cm, before the
distance fade. These are estimates from the stored offsets. See the check against
post-transform vertices below. The script
reports missing buffer views and skips the separate type 0 animation path.
Do not assume the live view has the same mesh record number as the saved draw.

**Corel control.** In ch7_pickup_route, wait 12 s, face -66, tilt -14,
wait 6 s, face -110, wait 6 s, face -66 and wait 6 s. Local veg-corel,
PT, heading -66.1 then -65.9, pitch -13.8. In the dry tuft above the fence
(`--box 145 74 178 108`), checks 57–61 and 81–85 each tested 5,610 samples.
Masked hits numbered 4,454 and 4,529. All had a caster at the same depth
within 1%, but only 3,450 and 3,570 matched the visible surface that closely.
The adjacent rock box (179 68 208 101) agreed on 4,739 and 4,752 of 4,785
total samples. The tuft discrepancy survives a turn away and back. It cannot
be explained simply by the whole plant being absent.

#### Corel tuft against rock (2026-12-30)

Sky crossings miss most of the motion here. For a pair of consecutive checks
keep only sites where both distances are positive in both checks. Count a step
when a distance changes by more than 1% of the smaller distance. The two tests
use the same sites. Projection jitter continues with the game clock stopped.

Repeat the Corel control in PT with combined build `eb0b8bbd10eb7f7a`, fixed
2× FG and one-second logs. After the tilt wait five seconds, then alternate
14 s live, 16 s frozen, 17 s live and 16 s frozen, saving a still at each end.
Camera (205438, −105694, 2524), heading −66.1 and pitch −13.8 throughout.
Use `python tools/measurements/vegetation_depth.py captures/veg-tuft 67 75 --box 145 74 178 108`
and the other ranges below. Each range ends about three seconds before the
still and covers 8,976 surface pairs. Repeat on the rock box above.

| Clock | Checks | Traced steps | Game steps | Both, same direction | Near / far disagreements |
| --- | --- | ---: | ---: | ---: | ---: |
| Live | 67–75 | 18.47% | 19.53% | 639 | 619 / 1679 |
| Frozen | 88–96 | 17.79% | 19.91% | 629 | 607 / 1678 |
| Live | 110–118 | 22.73% | 24.93% | 913 | 586 / 1668 |
| Frozen | 132–140 | 29.56% | 33.10% | 1375 | 604 / 1631 |

The rock stayed below 2.2% for either measurement. At the tuft, stopping
the clock did not remove the depth changes. In each set of 10,098 samples
the rays met something behind the game surface much more often than in front.
Of 9,072 disagreements, 7,000 hit masked record 23904, prefab 0 of group
`d39abe8c77625129` in this session. Check mask coverage before attributing
this to wind.

#### Corel mask thresholds (2026-12-30)

Repeat with the same group, prefab and dry tuft. Freeze the game clock
after framing. Keep scenery dithering at zero and character settings fixed.
Use a temporary VegetationAndHairFix ReloadKey of 127. Wait 16 seconds at
0.40, write SceneryThreshold 0.50 and press F16, wait 18 seconds and then
another 15 seconds. Restore 0.40, press F16 and wait 18 seconds. Save a
still after each wait. Require two logged rebuilds of the scenery pipelines.
An initial attempt without the key assigned had none and was excluded.

The three launches change only the environment ray mask cutoff in
`CopyMasks` in game_survey.hlsl. The visible threshold changes within
each launch. Compare checks three to twelve seconds before each still.
Register on median game depth in checks 73–79, matching log cm by normalized
correlation over the tuft plus 30 samples on each side in a ±10 sample
search. Shifts agree with a five-sample border. Report percentages of
all sites in the box, with the usual 1% distance tolerance.

| Ray cutoff | Visible | Checks | Ray nearer | Ray farther | Match |
| --- | --- | --- | ---: | ---: | ---: |
| 0.50 | 0.40 | 72–80 | 6.15 | 16.42 | 77.43 |
| 0.50 | 0.50 | 92–100 | 12.44 | 7.88 | 79.68 |
| 0.50 | 0.50 | 109–116 | 13.73 | 7.56 | 78.71 |
| 0.50 | 0.40 | 128–136 | 6.07 | 16.68 | 77.25 |
| 0.45 | 0.40 | 71–79 | 10.44 | 9.76 | 79.80 |
| 0.45 | 0.50 | 91–99 | 19.95 | 3.37 | 76.68 |
| 0.45 | 0.50 | 107–115 | 19.58 | 3.64 | 76.78 |
| 0.45 | 0.40 | 127–135 | 10.65 | 9.46 | 79.90 |
| 0.40 | 0.40 | 73–80 | 14.71 | 5.26 | 80.04 |
| 0.40 | 0.50 | 92–100 | 26.00 | 1.53 | 72.47 |
| 0.40 | 0.50 | 109–117 | 27.40 | 1.18 | 71.42 |
| 0.40 | 0.40 | 129–137 | 15.01 | 5.03 | 79.96 |

Pass `--records` to vegetation_depth.py. At 0.50 use veg-threshold2,
the original box and record 22304. For the 0.45 and 0.40 trials use
veg-ray45 and veg-ray40, subtract three and one from both x limits
respectively (correlations 0.965 and 0.970), and look for 22944 and 23840.
All three identify the same prefab by the log. A far record can be the
rock behind a blade. The check does not identify what the ray passed through.

At the visible default, 0.45 balances near and far errors better than
0.40. Both still disagree at one in five sites. At visible 0.50 both
trials are worse than the current cutoff. The one-bit mask samples a
single texel. Matching two threshold numbers cannot reproduce filtering,
mesh detail or wind. Leave the shipping settings unchanged. Check the
actual texture mip and UVs before trying to change coverage across assets.

**Paired filter check.** A diagnostic build ran a second camera ray on the
same samples in veg-bilin, heading −65.5, pitch −13.8. Interpolate the
four neighbouring one-bit values around the texel centre with wrapping
and keep at 0.50. At the default visible threshold the tuft improved
from 78.41% to 78.88% and from 78.42% to 79.14% agreement. The two
windows together recovered 375 sites and lost 255. All but six of
16,026 masked tuft hits used 512 × 512 masks. At visible 0.50 the gain
was 1.05 and 1.07 percentage points. This small change leaves most of
the discrepancy. No production filter change. These private dumps replace
caster distance with negative alternate distance and masked record IDs
with packed mask sizes. Exclude them from ordinary caster and mesh tests.

#### Corel triangle coverage before opacity testing

In a private diagnostic build (`d83e5dcbdb65ced0`), keep the ordinary
camera ray and trace a second ray with the same origin, direction and
instance mask. Use FORCE_OPAQUE and restrict the interval to 0.99–1.01
times the raster distance, retaining the 1 cm minimum. Store the negative
hit distance or zero in place of caster distance. Never treat these dumps
as caster measurements.

Repeat the frozen threshold route above. In veg-depth-band, the camera
held at (205437, −105694, 2524), heading −66.1, pitch −13.8. Register
each window against veg-threshold2 checks 73–79. Median log-depth
correlations were 0.967–0.971 at offset (−1, 0). Use [144,177) × [74,108)
for the tuft and [178,207) × [68,101) for the rock.

| Checks | Visible threshold | Traced nearer | Traced farther | No triangle within 1% |
| --- | ---: | ---: | ---: | ---: |
| 71–79 | 0.40 | 566 | 1865 | 0 |
| 91–99 | 0.50 | 1338 | 901 | 0 |
| 108–116 | 0.50 | 1345 | 828 | 0 |
| 128–136 | 0.40 | 588 | 1717 | 0 |

Each row has 10,098 tuft samples. All 34,452 rock samples also had a
triangle in range. At this angle even the 3,582 too-distant default
hits have geometry at the expected depth before opacity testing. Nearby
overlapping cards can satisfy this test. It does not establish that the
ray met the correct triangle or used the right UVs.

#### Four-bit Corel mask trial

In veg-alpha-four (`3eee29cd265b88c1`) keep the original ray. In
CopyMasks also store the red channel of 512 × 512 masks at the selected
mip rounded to the nearest fifteenth, eight values per word. For the
second ray use wrapped bilinear sampling at texel centres and keep
opacity ≥ 0.40. Limit this experiment to unflagged records of that size
in slots below 2048. This comparison changes both cutoff and filtering.
Use only the two scenery boxes. The alternate distance replaces caster
distance, negative for hits and zero for misses.

Same frozen sequence, camera (205422, −105701, 2524), heading −64.8,
pitch −13.8. Registration offset (−5, 0), correlations 0.950–0.953.
Each row compares identical rays within one run, 10,098 samples in
[140,173) × [74,108). The last columns count changes in agreement.

| Checks | Visible | Original near / far | Trial near / far | Fixed | Lost |
| --- | ---: | ---: | ---: | ---: | ---: |
| 73–81 | 0.40 | 614 / 1709 | 1132 / 512 | 1272 | 593 |
| 93–101 | 0.50 | 1359 / 843 | 2379 / 161 | 742 | 1080 |
| 110–118 | 0.50 | 1324 / 843 | 2342 / 154 | 757 | 1086 |
| 130–138 | 0.40 | 629 / 1704 | 1145 / 502 | 1270 | 584 |

At the visible default, agreement increased from 76.95% to 83.70%.
The rock control gained 71 matches in 17,226 samples. However, the tuft
had 1,034 more premature hits, and the 0.50 visible setting lost 667
matches overall. Keep the production mask. Test multiple cutoffs on
the same rays and check the visible material's sampler and UVs before
considering the extra memory or lighting cost. No wind or shadow
quality conclusion follows from frozen camera depth.

#### Same-ray opacity sweep and Chapter 13 routes

Private build `59dfbd715df199c2` retains the ordinary image and changes
the diagnostic channels. Run a second camera query to 1.01 times raster
depth without committing any masked hit. Record maximum opacity before
0.99 times raster depth and in the remaining interval. A solid hit in
either interval sets its maximum to one. For a chosen cutoff, a passing
near hit wins, otherwise a passing in-range hit agrees. Count a miss as
far. This classifies the first surface without retracing every cutoff.

The last two channels hold the negated packed maxima, three bytes each
from low to high for bilinear four-bit, bilinear two-bit and nearest
four-bit. Round each maximum to the nearest 1/255 before testing.
Only unflagged 512 × 512 records in the first 2048 slots use the trial
sampler. Other candidates keep the ordinary decision. Check nearest
at 128/255 against the production ray. Its decisions should agree since
four-bit values round to opposite sides of half. These are depth checks,
not measurements of shadow motion, image quality or frame time.

Corel veg-alpha-band used the same frozen sequence and offset (−1, 0)
as veg-depth-band. Check [144,177) × [74,108). Each row has 20,196 samples.
Compare the original to bilinear four-bit at 118/255 for the default
and 126/255 for the higher visible cutoff.

| Visible | Checks | Original near / far | Trial near / far | Original / trial matches |
| --- | --- | ---: | ---: | ---: |
| 0.40 | 74–82 and 131–139 | 1141 / 3568 | 1077 / 2597 | 15487 / 16522 |
| 0.50 | 94–102 and 111–119 | 2555 / 1711 | 1911 / 1594 | 15930 / 16691 |

At 118/255 the higher visible cutoff instead has 2795 near hits. A
single constant would still make this case worse in one direction.

Load the Chapter 13 manual saves through `tools/drive.py open` with PT,
`--ini FrameLimit/DynamicFG=0 LogSeconds=1` and the steps below in a
text file passed to `--steps`. The route starts with the party on foot.
Each step ends with a still. Wait for the last step before comparing
captures. Check the actual headings and camera position in the log.

Gongaga, from the airstrip gate toward the jungle, `gongaga_jungle.sav`:

```text
hold wait=12 face=35 tilt=-10 wait=12 big
leaves face=5 wait=10 big
path face=35 wait=3 hold=w,4 wait=10 big
```

In veg-alpha-band-gongaga the camera moved from (10260, 248293, 3545)
to (12132, 249667, 3708). At 118/255, the four-bit trial gained 141,
44 and 3598 matches across the full surface grids in checks 54–60,
69–75 and 92–97 respectively. The last view includes palms and scrub.
In [0,174) × [35,186) it recovered 2489 and lost 810. The first two
views in that box gained only two matches combined.

Grasslands, meadow west of Bill's Ranch, `grasslands_meadow.sav`:

```text
hold wait=12 face=-141 tilt=-10 wait=12 big
grass face=-110 tilt=-19 wait=10 big
meadow face=-141 wait=3 hold=w,4 wait=10 big
```

In veg-alpha-band-grasslands, the 118/255 trial gained 134 matches in
851,252 surface samples at rest (58–64) and 7,599 in 907,200 after walking
(99–105). The nearest control agreed in both. Exclude the middle view
(76–82) from this comparison. Its control lost 333 matches in 907,200.

#### Chapter 13 RenderDoc captures

Captured without the add-on, DLSS or HDR. Run `rdc_batches.py` with
`RDC_SHADERS` set to a separate directory per frame. The 15 environment
shader binaries match across all four frames. In these views the mesh
shader passes the first UV pair through COLOR.xy. The prepass
(`ps_167446`) samples red with a wrapped 4× anisotropic sampler, zero
view bias and an eight-phase noise threshold. The shadow shader
(`ps_167499`) uses a fixed 0.50 threshold.

| Route | Frame | Prepass event | Element / material | BC4 resource | Side |
| --- | ---: | ---: | ---: | ---: | ---: |
| Grasslands start | 10324 | 3626 | 7 / 25 | 173898 | 256 |
| Grasslands approach | 12801 | 3418 | 7 / 25 | 381852 | 512 |
| Gongaga start | 23568 | 4342 | 0 / 5 | 693236 | 128 |
| Gongaga approach | 25557 | 4260 | 0 / 5 | 938704 | 512 |

Save all levels with `rdc_textures.py`. Compare each start texture's
`tex<ID>_mip<N>.bin` to the approach at N+1 in Grasslands and N+2 in
Gongaga. Every level matches byte for byte. Both 512² top levels have
SHA-256 prefix `c5901d14d08fa0a4`. With `bc4.py` at 0.50, this blade
mask keeps 23.57%, 19.07% and 15.00% of texels at 128², 256² and 512²
respectively. Screen coverage and live mask refresh latency remain unmeasured.

Replay the approach events with `rdc_meshdispatch.py` (`RDC_SAVEBUF`),
`export_masks_reference.py` and `masks_test.exe <reference> --gbv`.
Grasslands 3375 and 3418 and Gongaga 4260 passed. Gongaga 4217 initially
passed the streaming checks but failed the 0.5% decode comparison at element 4.
Use `--dump <directory>` to inspect slots 58 and 59. Both bind resource
617431. Each differs at 28/4096 texels (Python values 123–130), with
2556 GPU bits set versus 2554 in Python.

The independent `bc4_probe.hlsl` test uses one block for each possible
endpoint pair, with selectors 0–7 in its first two rows. On the RTX 5070 Ti
(driver 621.47), 2296 of 524288 decisions at 0.50 differed from the
specification decoder. Every decision matched the [measured BC4
decoder](recon.md#masked-surfaces-where-the-game-cuts-out-leaves-and-hair-2026-11-08) in `tests/textures.hpp`.
The test selects a CPU model only after zero disagreements on this probe.
Every copied bit must then agree with that model. Unknown interpolation
retains the 0.5% limit. Every run checks the Python bits against the BC4
bytes and rejects differences outside the near-threshold band.

All four replays passed with GPU validation, 56 mask upgrades, zero
downgrades and no debug layer errors. All 9,515,424 comparisons matched
the measured model, including both uses of 617431. Counts include repeated
materials. Flipping bit zero of `mask_58.bin` in a separate copy of 4217
failed at that slot. Use `--gbv --dump <directory>` together to inspect
the bits with validation active.

#### Corel rejected candidates and source opacity

Private build `2a0bce0574ac1a8d`, veg-candidates. On the production camera
query, count every non-opaque triangle offered within 1% of raster depth
and every rejection there. Save the first ten per ray with hit distance,
instance, geometry, primitive, record, barycentrically interpolated UV,
facing and keep state. In CopyMasks also save the selected source mip
at 16 bits per texel. At those UVs read its nearest and wrapped bilinear
opacity. These are diagnostic files with a different layout.

The camera held at (205419, −105702, 2524), heading −64.6 and pitch −13.8.
Registration on log depth in the cropped area gave (−6, 0) in every
window, correlations 0.819–0.839. Count the tuft in [139,172) × [74,108).
Each row has 20,196 rays. A ray beyond the 1% band or missing counts as far.

| Visible | Checks | Near / match / far | Far with a rejection | Candidates saved / offered | Rays over ten |
| --- | --- | ---: | ---: | ---: | ---: |
| 0.40 | 73–81, 130–138 | 1151 / 15614 / 3431 | 3431 | 81246 / 86406 | 1423 |
| 0.50 | 93–101, 110–118 | 2492 / 16017 / 1687 | 1687 | 72066 / 76645 | 1299 |

All 153,312 saved decisions agreed with the nearest source texel at
0.50. Slot 491 accounted for 153,043 of them. In unmodded RenderDoc
frame 15965 the corresponding 2048² BC4 texture is 278586, prepass
3435, element 8 material 0, table index 310, view starting at mip 0.
Compare its mip 2 at each logged UV using the measured BC4 decoder.
Nearest and bilinear values agreed with the in-game diagnostic to
within 0.0000001. The two runs need no pixel alignment for this test.

At visible 0.40, restrict far rays to complete lists containing only that
mask. All 3062 had a candidate within 0.15 mm of raster depth. With
wrapped bilinear at 0.40, at least one recorded candidate would pass on
1793 of those rays at mip 0, 2895 at mip 1 and 2210 at mip 2. Candidates
in this band alone cannot predict earlier hits. A different card could
also cross at this depth. This does not establish the rasterizer's
per-pixel mip or triangle identity.

#### Corel source mip comparison

Private build `3375d5f8cdef2302`, veg-levels. Identify the 2048² texture
above by six partial-opacity texels in mip 2. Copy its first three mips
as 16-bit normalized red. On the same camera rays, iterate candidates
up to 1.01 times raster distance without committing a masked hit. Count
whether each method kept anything before the band and anything within
it. Include committed opaque geometry. Earlier hits take precedence.
Keep other materials unchanged. Restore the ordinary query and its
output for the control, and also classify with the original one-bit
test in the second query. The latter and nearest 512² at 0.50 reproduced
the original near, match and far classifications at every tested site.

Frozen camera (205436, −105695, 2524), heading −66.0, pitch −13.8.
Registration (−1, 0), correlations 0.9705–0.9777. Tuft [144,177) ×
[74,108), rock [178,207) × [68,101). Visible 0.40 uses checks 72–80
and 129–137. Visible 0.50 uses 92–100 and 109–116. Except for the
original, the ray cutoff follows the visible setting. The last column
counts individual changes from the original. Bilinear wraps at the edges.

| Visible | Tuft test | Near | Match | Far | Gained / lost |
| --- | --- | ---: | ---: | ---: | ---: |
| 0.40 | Original 512² nearest at 0.50 | 1185 | 15822 | 3189 | — |
| 0.40 | 512² bilinear | 2302 | 16976 | 918 | 2390 / 1236 |
| 0.40 | 1024² nearest | 1651 | 17430 | 1115 | 3167 / 1559 |
| 0.40 | 1024² bilinear | 670 | 19205 | 321 | 3977 / 594 |
| 0.40 | 1024² bilinear, four-bit texels | 759 | 19031 | 406 | 3876 / 667 |
| 0.40 | 2048² bilinear | 729 | 15959 | 3508 | 2702 / 2565 |
| 0.50 | Original 512² nearest at 0.50 | 2447 | 15160 | 1467 | — |
| 0.50 | 512² bilinear | 1502 | 15873 | 1699 | 1542 / 829 |
| 0.50 | 1024² nearest | 2087 | 16104 | 883 | 2493 / 1549 |
| 0.50 | 1024² bilinear | 895 | 17899 | 280 | 3305 / 566 |
| 0.50 | 1024² bilinear, four-bit texels | 954 | 17766 | 354 | 3218 / 612 |
| 0.50 | 2048² bilinear | 1207 | 15623 | 2244 | 2742 / 2279 |

At 1024² bilinear, agreement rose in each window. Overall it went
from 78.34% to 95.09% and from 79.48% to 93.84%. The rock gained 83
and 82 matches respectively, with 22 → 30 early hits at 0.40 and
72 → 35 at 0.50. Keeping the ray cutoff at 0.40 when visible is 0.50
gave 3286 early tuft hits, up from 2447.

This comparison is specific to one mask at one distance. The visible
image still used the production renderer. Test a change of distance,
other materials, wind, moving shadows and cost before choosing a storage
or filtering policy. A dense 1024² four-bit mask takes 512 KiB, 16 times
the current 32 KiB slot. The four-bit rows simulate quantization at
sample time. They give no timing or memory measurement.

#### Corel opacity by distance and camera motion

In the live Chapter 7 scene, private build `d5286cf7c70394e1` (veg-range)
repeats the [same-ray test](#corel-source-mip-comparison) on the entire
480 × 270 depth grid. Keep the normal picture and the default ray query.
Count rays that encounter the identified grass mask before 1.01 times
raster distance. Bin by the closest such triangle, even if its texel
fails the mask. Opaque geometry and the decisions on all other materials
still count. As before, a hit more than 1% early takes precedence over a
hit in the band. A gap is a miss or a hit over 1% too far away.

Start at heading −66°, pitch −14°. Pan left and right, each for five
seconds at one mouse count per 10 ms. Face −77°, move forward 1.45 s,
tilt to −9° and repeat six-second pans. Back up 2.3 s and look at −66°,
pitch −12°. The game clock runs throughout. Compare visible cutoffs
0.40 and 0.50, with zero dither. The ray alternatives use the same
cutoff as the picture. Production keeps its 512² nearest test at 0.50.

Use the settled checks 2–11 s before each still and the middle of each
pan, from 1 s after the previous still to 0.4 s before the requested
turn ends. The second query with production decisions and the independent
512² nearest control agreed with the original depth classes on all
13,508,375 valid samples in 106 checks. Of these, 1,911,372 rays crossed
the target material. The table shows the percentage within 1% of visible
depth. Each fixed resolution uses wrapped bilinear filtering.

| Visible | Distance or movement | Rays | Production | 2048² | 1024² | 512² |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 0.40 | 6–8 m | 152,962 | 74.99 | 95.76 | 83.97 | 73.94 |
| 0.40 | 12–16 m | 247,235 | 85.21 | 87.75 | 95.83 | 88.38 |
| 0.40 | 24–32 m | 116,740 | 90.07 | 85.03 | 90.34 | 96.50 |
| 0.40 | Pans | 357,726 | 84.46 | 90.99 | 92.07 | 86.32 |
| 0.40 | All | 1,310,152 | 84.48 | 90.38 | 92.12 | 86.82 |
| 0.50 | 6–8 m | 69,161 | 74.87 | 96.24 | 86.77 | 77.01 |
| 0.50 | 12–16 m | 136,086 | 86.43 | 89.53 | 95.75 | 88.88 |
| 0.50 | 24–32 m | 69,734 | 91.24 | 86.94 | 90.09 | 96.72 |
| 0.50 | Pans | 122,874 | 86.66 | 90.05 | 93.60 | 89.79 |
| 0.50 | All | 601,220 | 85.58 | 91.17 | 92.82 | 88.52 |

The selected bands illustrate where the best resolution changes.
Pans and all-distance totals include the other bands too. The route
contains more near views at 0.40, so compare methods within each row.
At 0.40 the fixed 1024² method reduced gaps from 122,420 to 26,017,
but early hits only fell from 80,855 to 77,267. At 0.50 this method
lost 1.15 percentage points in the 24–32 m band. A fixed 1024² mask
would miss the near and distant improvements. These are sparse camera
checks at roughly one-second intervals. They do not measure flicker
between frames or the motion of the shadows.

#### Corel opacity with projected UV gradients

Private build `ffb961cf0a2579ec` (veg-grad) samples one ray per 4 × 4
block of the check grid, chosen by a hash of the block index. Omit the
last two rows. Keep the normal depth result and classify the other
materials and opaque geometry as in [the full-grid comparison](#corel-opacity-by-distance-and-camera-motion).
For the target grass log **every** candidate up to 101% of visible depth,
its keep bit, distance, UV and the change in UV to each neighbouring
pixel of its raster quad. Use a new live session with a 1.35 s approach,
2.8 s retreat and pans at both cutoffs. Apply the same timing windows.
The different routes and sampling grids change the control percentages.

For each candidate, take the triangle's three original positions and
UVs from the same slots used for tracing. The object-space ray hit
transformed to the world agreed with barycentric interpolation to
within 1 mm. Intersect adjacent pixel rays with that triangle's plane,
including outside the triangle. Use the jittered view and the pixel's
parity for the signed one-pixel steps. The prepass in RenderDoc 15965,
shader 273742, reads `View_TemporalSamplerBias.w` at byte 2492.
The live check read −1 there at 1920 × 1080. The add-on log confirms
that the game's wrapped 4× sampler was upgraded to 16×.

With the game closed, replay the 12 original BC4 levels of resource
278586 in a D3D12 compute shader. Pass the UV differences scaled by
`exp2(bias)` to `SampleGrad`. Select the first accepted depth band
per ray, including the unchanged hits. All 700,459 nearest 512²
decisions at 0.50 reproduced the recorded keep bits. The resulting
classes agreed with production at all 624,914 valid sites, including
87,870 target rays. Each of two replays with GPU-based validation
reported zero debug errors and produced identical counts.

| Visible | Method | Early | Within 1% | Gap | Agreement |
| --- | --- | ---: | ---: | ---: | ---: |
| 0.40 | Production | 2,525 | 42,674 | 4,151 | 86.47% |
| 0.40 | 1024² bilinear | 2,393 | 45,990 | 967 | 93.19% |
| 0.40 | 16× without view bias | 3,003 | 44,617 | 1,730 | 90.41% |
| 0.40 | 4× with view bias | 188 | 48,824 | 338 | 98.93% |
| 0.40 | 16× with view bias | 106 | 48,956 | 288 | 99.20% |
| 0.50 | Production | 3,605 | 33,142 | 1,773 | 86.04% |
| 0.50 | 1024² bilinear | 2,034 | 35,907 | 579 | 93.22% |
| 0.50 | 16× without view bias | 1,676 | 34,845 | 1,999 | 90.46% |
| 0.50 | 4× with view bias | 180 | 38,154 | 186 | 99.05% |
| 0.50 | 16× with view bias | 110 | 38,265 | 145 | 99.34% |

Biased 16× gained 6,322 matches and lost 40 at 0.40. It gained 5,139
and lost 16 at 0.50. It beat production and fixed 1024² in all 79
checks. During pans, agreement rose from 85.99% to 99.29% and from
84.70% to 99.41%. Clamping the finest available mip to 1024² reduced
overall agreement to 96.20% and 96.24%. Sampling just a trilinear
footprint from the smaller singular value of the UV gradient, bounded
below by the larger one divided by 16, gave 97.44% and 97.23%.

The location of the discrepancy is now clearer. The change in texture
coordinates across a pixel and the game's bias explain most of the
depth disagreement on this material. Exact raster triangle identity
remains unverified. The replay uses 2,796,216 bytes of BC4 data for
this mask alone, before allocation overhead. It establishes a reference
for camera rays. Shadow and bounce rays need their own treatment.
The visible game still uses production masks. No live performance or
visual benefit is claimed.

#### Grasslands blade opacity with projected UV gradients

Repeat the [Corel GPU replay](#corel-opacity-with-projected-uv-gradients)
on the [Chapter 13 blade mask](#chapter-13-renderdoc-captures), private
build `b22180c4139978b3`, veg-grad-meadow. Use the saved meadow route
and both scenery cutoffs with the clock running. Face −141° at pitch
−10°, then face −110° and tilt toward −19°. Return to −141°, walk
forward for four seconds, and pan both ways for six seconds each at
one count per 10 ms. The first and last views were (139114, −47056,
7409) and (137292, −48534, 7619). Pitch after the tilt was −17.6°.

Identify the mask at copy time by eight partial red values per level.
Record the available top level per candidate. The 256² mask in check
78 had become 512² in check 79 when the camera tilted, before the walk.
Use all ten original BC4 mips of resource 381852 from frame 12801.
Clamp the finest accessible level to the recorded one, 256² for 83,748
candidates and 512² for 1,364,856. The recorded view bias was again −1.

All 1,448,604 nearest decisions reproduced the live keep bits. The
control agreed at all 501,998 valid samples in 63 checks. The table is
restricted to the 199,853 rays crossing this mask. The gap column
includes missing hits. The visible picture still uses production rays.

| Visible | Method | Early | Within 1% | Gap | Agreement |
| --- | --- | ---: | ---: | ---: | ---: |
| 0.40 | Production | 2,008 | 109,660 | 22,776 | 81.57% |
| 0.40 | Finest available bilinear | 2,110 | 114,373 | 17,961 | 85.07% |
| 0.40 | 16× without view bias | 13,118 | 118,756 | 2,570 | 88.33% |
| 0.40 | 4× with view bias | 1,973 | 131,424 | 1,047 | 97.75% |
| 0.40 | 16× with view bias | 1,345 | 132,199 | 900 | 98.33% |
| 0.50 | Production | 1,804 | 56,886 | 6,719 | 86.97% |
| 0.50 | Finest available bilinear | 1,588 | 57,351 | 6,470 | 87.68% |
| 0.50 | 16× without view bias | 5,143 | 58,172 | 2,094 | 88.94% |
| 0.50 | 4× with view bias | 866 | 64,197 | 346 | 98.15% |
| 0.50 | 16× with view bias | 564 | 64,547 | 298 | 98.68% |

The biased 16× sampler improved every check. At 0.40 it gained 22,647
matches and lost 108. At 0.50 it gained 7,719 and lost 58. The pan
scores went from 82.62% to 98.73% and 87.23% to 98.64%. Giving the
sampler the full 512² texture even in the starting view lost four
matches overall. On this route the largest gains came from how the
available levels were sampled.

Both D3D12 replays ran twice with GPU validation and zero debug errors.
Reports matched byte for byte. At Corel check 69 and Grasslands check
64, an independent scalar reduction reproduced the 17 results. A wrong
record count and a flipped keep bit were rejected on each replay.

Use the biased sampler as a camera-ray reference when evaluating a
bounded live implementation. Measure frame time, residency and response
to texture upgrades. Check wind and shadows in motion separately. The
camera's projected pixel cannot supply the footprint of every light ray.

### Live grass opacity trial

The private build compares the original nearest one-bit test with a
filter using up to four taps along the major axis of the projected
pixel. Each tap interpolates within and between mip levels. A D3D12
replay of 2,149,063 recorded candidates with GPU validation reported
zero errors. At 0.40, four taps reached 97.87% agreement in Corel and
96.90% in the Grasslands. Eight gave 97.88% and 96.96%. The hardware
16× reference above still wins. Four shader taps and a 4× hardware
sampler are different tests.

The live trial recognizes only the two measured materials by texture
size, mip count and selected texels. Each mip is copied once from the
game, storing a wrapped 2×2 quad of R8 opacities per texel. Two fixed
banks plus tracking use 23 MiB beyond the mask and lamp allocation.
Other materials keep their existing tests. The two reserved banks avoid
eviction in this test. A fixed bank per texture would use too much
memory across the game.
The modified survey and mask test passed on Grasslands 3418 and Gongaga
4260 under GPU validation. The four 512² outputs checked had zero byte
differences, including the wrapped edges.

In PT, take the first committed camera hit on each path on the same
frame and compare with visible depth. Count a ray if the filtered query
encountered the material. Include hits in front and behind, and misses.
Use a 480×270 grid, 0.40 scenery, no dither and the view's mip bias.
Check stationary views from 11 to 2 seconds before the still, and pans
from 1 second after the preceding still until 0.4 seconds before the
nominal end. These live denominators differ from the recorded candidate
lists above. The fit check separately traces past surfaces the game does not show.

| Route | Checks | Rays | Within 1% before | Within 1% after | Early before → after | Far or miss before → after |
|---|---:|---:|---:|---:|---:|---:|
| Corel | 43 | 872,049 | 86.46% | 97.89% | 43,027 → 5,818 | 75,036 → 12,594 |
| Grasslands | 45 | 2,164,412 | 81.69% | 96.72% | 19,927 → 21,639 | 376,269 → 49,412 |

Every selected check improved. Grasslands gained 337,466 matches and
lost 12,321, with 1,712 more early hits. Inspect those early hits before
adopting the change. Across the entire routes, including load and
movement, 276 of 318 checks encountered the materials and all 276
improved. None reported an invalid gradient or a changed class or
shadow decision outside the tagged rays. Grasslands sampled 64² on
check 20, 256² on 21–75 and 512² on 76–159. Agreement in the checks
either side of the last upgrade was 95.14% and 95.02% with filtering.

For a separate shadow probe, trace from visible depth toward the sun
with a 1 cm minimum distance, screen-parallel pixel offsets, no mip
bias and a 0.50 cutoff. The real direct light pass uses a surface
normal, a receiver offset and the sun disc. It does not use these
binary results. Corel lost 19,841 blocked rays and gained 7,681 out of
425,872. Grasslands lost 35,499 and gained 107,010 out of 1,104,259.
Neither net change establishes accuracy.

Compare adjacent checks at identical logged camera coordinates and
angles in the stationary segments. Keep visible depths within 0.1% of
each other and rays that encountered a target on either check. The
blocked state changed on 6.72% → 5.74% of 141,638 Corel pairs and
18.06% → 11.03% of 449,594 Grasslands pairs. These are roughly
one-second samples, sensitive to projection jitter and real motion.

Two 96-frame HDR recordings held nearly the same meadow view for
4.22 and 4.25 seconds. No event reached the six-tile pop test in
`film.py`. Trackable details hardly moved. Over 0.8 s, the 99th
percentile displacement stayed below 0.05 output pixels on each take.
Match SIFT features mutually on frame zero at a 0.65 ratio, reject
offset outliers and use at most one match per 20-pixel cell in each
view. In 408 matched 11×11 patches after a two-pixel Gaussian blur,
the 95th percentile of each pixel's 5–95% temporal span rose from
1.19 to 1.35 codes on an 8-bit PQ scale. Of 1,666 trial changes over
0.05 PQ at roughly 90 ms intervals, 1,655 were within 32 pixels of
the crop's left edge. The control had none. The cameras differed by
0.6° in heading and 1° in pitch. Repeat with a fixed pose before
attributing a visible flicker change. The meadow was too still to
judge wind.

As a separate moving-shadow check, enable the existing opt-in
`InspectMeshViews=12` palm refit in both builds. Repeat the
[wall test](#stationary-palm-shadow-on-the-promenade-wall) with
PT, game lighting and PT. Register the game-lit pictures only.
The trial shifted 25 pixels horizontally at 0.990 correlation.
At the 2.002 s period, p95 luminance amplitude in 8-bit PQ codes
was 0.531 / 2.958 / 0.503 on the original and 0.563 / 3.105 / 0.583
on the trial. Adjacent sunlit plaster stayed at or below 0.054.
Both builds rendered a much weaker swing than the game. The writer
dropped six trial check grids 24 seconds before recording. All 480
film frames and all 52 grids during recording were present. No trial
grid at the wall encountered the target grass. This tests the palm
path separately from blade deformation.
The current renderer cycles three scene regions. The log checker
requires completed refits in all three by default. Use `--regions 2`
for the earlier two-region runs.

#### Performance in the dense meadow

Alternate three launches of each build. Use the same Chapter 13 save,
PT Performance, fixed 2× frame generation, 1920×1080 input, 3840×2160
output and Ray Reconstruction. Walk for four seconds and settle for
nine. Disable films and image dumps. The six stationary cameras were
within 18 cm on each axis and 0.4° in pitch. All headings were −140.6°.
Use seconds 3–23 of each 26-second PresentMon run. Check independent
flip, the QPC timeline and strict alternation of GPU busy times above
and below 1 ms. Time rendered frames between successive heavy presents
and use display intervals for displayed FPS. All 4,122 logged scene
checks in the corresponding windows passed. Direct lighting replaced
4,122 sun draws and skipped zero passes.

| Pair | Mean rendered ms, original → trial | Change | p95 ms, original → trial | Change in dedicated MiB |
|---|---:|---:|---:|---:|
| 1 | 28.83 → 29.16 | +0.33 | 30.24 → 30.32 | +30.3 |
| 2 | 29.15 → 29.21 | +0.05 | 30.33 → 30.55 | +29.2 |
| 3 | 28.86 → 29.33 | +0.48 | 30.08 → 30.34 | +32.3 |

Median paired cost was 0.33 ms. Median displayed FPS was 69.31 → 68.47.
Run p99 differences ranged from −0.39 to +0.67 ms. The process's
dedicated usage is the median of 25 one-second Windows counter samples
per launch. The median paired increase was 30.3 MiB. The renderer's
separate usage log showed +17, +29 and +24 MB. These are whole-game
measurements at one location. The first filmed meadow trial hit the
known shutdown fault at `exe+0xb58879` after recording. No timing run
did. The replay harness verified the saves, installed add-on and INI.

#### Native opacity textures on the recorded rays

The four-tap model increased early hits in the meadow after the walk.
On the earlier 0.40 candidate replay it also raised early hits from
2,008 to 2,130. The reference 16× sampler cut them to 1,345. To separate
the sampling method from storage precision, load each original BC4 mip
on the GPU, round to R8 or R16 UNORM, write aligned rows and copy them
into dedicated D3D12 textures. Only expose the copies as shader inputs
after the copy and resource transition. Use the same gradients,
finest-level clamp and hardware 16× anisotropy as the BC4 reference.

| Storage | Two allocated mip chains | Corel at 0.40 / 0.50 | Grasslands at 0.40 / 0.50 |
|---|---:|---:|---:|
| R8 | 5.75 MiB | 99.18% / 99.33% | 98.31% / 98.67% |
| R16 | 11.375 MiB | 99.20% / 99.34% | 98.33% / 98.68% |

R8 gave 1,361 early hits in the meadow at 0.40. At the two cutoffs
respectively, R8 changed 676 and 540 of 2,149,063 candidate decisions
relative to BC4. R16 changed none. Both validated replays returned
identical results and zero debug errors after correcting the test's
descriptor binding during the copy. The allocations exclude staging,
descriptors and the original textures. These are offline results.

#### Live native opacity on grass

The 31 December 2026 development build uses two dedicated R8 UNORM mip
chains, 2048² for the Corel tuft and 512² for the meadow blade. The
game supplies every level at runtime. These two material signatures
let the experiment measure native filtering without guessing which
other masks follow the same rules. Other surfaces and incomplete
chains use the existing mask. The camera test uses the view bias and
a 0.40 cutoff. Sun rays use a receiver plane, zero bias and 0.50. Both
use SampleGrad and 16× anisotropy. This does not change the visible
opacity shaders or the indirect light rays.

The two texture allocations take 5.75 MiB. The aligned copy buffer
and bookkeeping take another 5.78 MiB before heap rounding. The first
version repeatedly copied resident levels. Claim each level once on
the GPU and wait for the scene submission to complete before sampling.
This reduced the number of copy batches in two meadow runs from 5,669
to six despite the second run being longer. Corel used three. The
mask copy test with GPU validation matched all 1,048,576 checked R8
texels on the Grasslands and Gongaga fixtures.

Use the same routes, settled intervals and 1% depth tolerance as
the [earlier trial](#live-grass-opacity-trial). Compare ordinary and
native first hits on the same rays that tested these materials. No
change in depth class or hard sun state was seen outside the tagged
queries. The two PT routes improved on all 84 selected checks. One
sun probe in the field view took the gradient fallback.

| PT route | Rays | Depth agreement | Early hits | Too far or missing |
| --- | ---: | ---: | ---: | ---: |
| Corel | 801,836 | 86.34% → 99.22% | 39,852 → 768 | 69,641 → 5,464 |
| Grasslands | 2,040,236 | 81.55% → 98.08% | 19,285 → 8,948 | 357,141 → 30,294 |

The meadow streamed from 64 through 256 to 512. One intervening
check on the PT route had no native tags. In the RT walk the last
256 check and first 512 check reached 98.45% and 98.00%. Across 17
RT checks at the two stops, 718,075 tested rays went from 82.25% to
98.06%. RT with GI and PT use the same direct lighting shader.
With RT GI and reflections off, the separate sun shader bound the
textures 3,407 times without fallback. Its 18 camera checks went
from 81.08% to 97.68%. This configuration supplies no sun vector to
the auxiliary visibility probe, so it has no such comparison.
In the two PT sessions the shared direct pass bound the textures
13,679 times and fell back on 21 calls. The fit pass never fell back.
The shared pass is labelled PT and the separate pass RT in the logs.

In the separate 1 cm hard sun probe, 17,945 Corel rays lost shadow
and 7,522 gained it. In the meadow, 33,998 lost shadow and 104,573
gained it. At stationary cameras, keep successive depths within 0.1%
and a target on either sun trace. The blocked state changed on
7.36% → 6.47% of 135,363 Corel pairs and 17.08% → 9.93% of 480,752
meadow pairs. This probe omits the real sun disc and surface offset.

#### Where the meadow darkens

For each visible blade hit within 1% of depth, take its mesh-local
height and instance index. Sample eight directions over the upper
hemisphere from the hit, starting 3 mm away. Count blockers within
40 cm. Compare heights below 7 cm and at least 20 cm within each
instance on each check. Keep at least ten points in both bands and
weight those comparisons equally. These are repeated observations.
The rays measure enclosure. They omit transmission and the intensity
of light in each direction.

| Stationary view | Check and instance pairs | Blocked above, low / high | Blocked toward sun, low / high |
| --- | ---: | ---: | ---: |
| Start | 376 | 45.8% / 5.1% | 32.2% / 2.0% |
| Field | 436 | 44.7% / 5.8% | 26.7% / 2.7% |
| After walking | 941 | 46.6% / 4.4% | 37.7% / 8.6% |
| Return from pan | 912 | 46.1% / 4.2% | 38.1% / 9.3% |

In the close view after the walk, below 5 cm, the ordinary mask
blocked 41.8% of upward samples and the native one 48.0%. The last
view gave 41.6% and 47.7%. Less of the sky and sun is visible from the lower blades even
without a height multiplier.

#### Scenery opacity with the clock stopped

After the last pan, hold the same camera and freeze the game clock.
Film four 72-frame HDR10 takes at 960 × 840 output pixels in the
meadow. Rebuild the scenery pipelines between settings. Keep the
character and LOD fades unchanged. For stability, reuse the 9,565
screen positions where a target candidate appeared in at least half
of the initial take's adjacent checks. For each pixel sort luminance
in 8-bit PQ units and subtract the fourth lowest from the fourth
highest. A smaller span means steadier brightness.

| Scenery cutoff | Dither strength | Median span | p95 span | Share over 5 codes |
| --- | ---: | ---: | ---: | ---: |
| 0.40 | 0 | 1.47 | 3.65 | 1.18% |
| 0.50 | 0 | 1.56 | 3.92 | 1.55% |
| 0.50 | 1 | 2.92 | 6.39 | 14.29% |
| 0.40 repeat | 0 | 1.44 | 3.59 | 1.01% |

For brightness, project blade hits to the output and average linear
luminance over 3 × 3 pixels and the take. Keep positions on blades
through all seven or eight nearby depth checks with under 0.1% depth
range and under 2.5 cm height range. At 0.40, median luminance was
36.6 vs 54.5 cd/m² at the bottom and top, then 37.8 vs 52.8 on the
repeat. With at least three samples per band, 20 of 24 clumps and
17 of 18 on the repeat were darker at the base. Tone mapping, the
blade colour and reconstruction all affect these readings.

The fixed cutoff trades away some partial coverage. On seven checks
per take, select pixels where both solid 0.40 takes usually see the
near blade and solid 0.50 usually sees a surface over 2.5% farther
away. Require at least four depths within 0.25% of each surface,
a confirmed blade on the near samples and consistent near medians.
Of 60,847 eligible points on the full view, 690 qualified. The
dithered take matched the near depth within 1% on 2,429 of 4,830
observations. This is a selected edge sample. It cannot tell us the
best cutoff for all scenery. In particular the two 0.40 takes matched
the near depth on 66.7% and 89.4%, sensitive to subpixel sampling.

The 0.50 takes vary only the visible test. The trial camera rays
still use 0.40. Use the displayed measurements for this comparison.
Keep 0.40 with the scenery noise disabled for now.
The next edge test should check coverage across mip transitions and
moving cameras before changing the global cutoff. The 4.38 s live
hold had no six-tile pop, but its 99th percentile tracked movement
was only 0.04 output pixels over 0.8 s. Reuse the earlier matching
method against the ordinary build's film. On 324 matched patches the
p95 temporal span after smoothing went from 1.22 to 1.23 codes.
Different camera heights and pitch limit this comparison.

#### Frame time with native opacity

Repeat the [dense meadow timing protocol](#performance-in-the-dense-meadow)
with the unmodified source and the optimized build. The six median
camera positions spanned 12, 10.5 and 8 cm along the three axes.
Heading was −140.6° and pitch varied by 0.6°. All 8,318 presentations
used independent flip and the expected alternation. The logs showed
4,147 direct passes, no skips and no fit failures. Between the first
and last log samples of the three trial windows the fully resident
meadow texture stayed bound for 2,000 shared direct passes, with no
binding fallback or additional copy batch.

| Pair | Rendered ms, ordinary → native | Change | p95 ms, ordinary → native | Change in dedicated MiB |
| --- | ---: | ---: | ---: | ---: |
| 1 | 28.57 → 28.93 | +0.36 | 29.94 → 30.09 | +7.5 |
| 2 | 29.33 → 28.76 | −0.56 | 30.42 → 29.81 | +22.5 |
| 3 | 28.60 → 28.94 | +0.34 | 29.65 → 30.12 | +26.8 |

The median paired change was +0.34 ms per rendered frame and +22.5
MiB of dedicated process memory. Median displayed FPS was 69.94 →
69.12. The spread includes small camera differences and run-to-run
variation. This test does not resolve a speed difference between the
native and earlier manual filters.

#### Rechecking the native bindings

A separate trial took a private copy of each needed CPU descriptor
when the game wrote it. It then checked the copies into the active
view heap before using them. In the compute pass, old graphics tables
on a different view heap cannot still be valid. Dropping only those
records avoided late fallbacks. The previous run had 12 in Corel
and 10 in the Grasslands. With that change both runs had zero after
the relevant textures arrived. Unknown copies still use the packed mask.

At the same 1% tolerance, Corel PT went from 732,364 to 841,171
matches in 848,145 rays. Grasslands full RT went from 622,322 to
741,294 in 755,872. All 42 and 17 checks respectively improved.
After walking into the meadow, 926 further comparisons at the base
and tips of clumps gave 46.8% and 4.1% occlusion within 40 cm.

Three more pairs in the dense meadow used the 0.1.5 preview as the
control, with fixed 2× generation. The logs covered 4,012 direct
passes without skips or fit failures and 1,882 uses of the native
textures between trial snapshots without a fallback. All 8,304
presentations used independent flip. Median rendered FPS was 34.90
vs 34.63 and displayed FPS was 69.79 vs 69.26.

| Pair | Rendered ms, ordinary → native | Direct ms change | Indirect ms change |
| --- | ---: | ---: | ---: |
| 1 | 28.66 → 28.67 | +0.26 | +0.04 |
| 2 | 28.66 → 30.03 | +0.29 | +1.01 |
| 3 | 28.52 → 28.88 | +0.30 | +0.12 |

Direct and indirect timings are per-frame averages weighted by the
number of frames in each log window. The second run spent more time
in the indirect pass, which still uses the old mask. The cause is
unresolved. Dedicated memory changed by −23 to +34 MiB. Median camera
positions varied by up to 20 cm and pitch by 0.6°. These builds use
two recognized masks and assume one submission per recorded list.
The 0.1.6 archive keeps the ordinary masks.

### Native grass sampling in 0.1.8

The combined add-on now enables `NativeVegetation` by default. It matches two
live opacity textures by dimensions, level count and texels. Corel supplied
the 2048 tuft. The same blade texture streamed at 64, 128, 256 and 512 in
the meadow and jungle trials. Each level is copied once into the R8 staging
area, then transferred to the private texture. Only a completed scene fence
can make that level eligible. Missing data, unrecognised materials, indirect
rays and incompatible bindings keep the packed mask. The ZIP contains no game
textures. See [settings](settings.md#developer-controls) for the opt-out.

The visible test projects a pixel onto the candidate triangle. It uses
anisotropic wrap, the current undithered scenery cutoff and the w component
of `View_TemporalSamplerBias` at byte 2480. Reflection found this float4 at
the same offset on all eight mesh and pixel shaders from the four approach
draws. The camera keeps the packed test when the scenery patch is off or
dithered. Direct sun uses receiver-plane gradients, zero bias and a 0.50
cutoff. No height-dependent multiplier was applied.

The descriptor mirror follows CPU writes and copies, checks the entire
pass and gives each bound version an immutable GPU slot. It leaves the
original tables alone if any source is unknown or capacity is exhausted.
Run `RayTracing/build/leaf_views_test.exe` for reuse, expiry, heap identity,
exhaustion and resubmission after the original heap is gone. It returned
the original four words with no GPU validation messages. Running
`masks_test.exe FOLDER --gbv` on the four [approach fixtures](#chapter-13-renderdoc-captures)
matched all 1,398,100 R8 texel comparisons across the ten blade levels.
This counts repeated bindings of the same textures on the tested device.
The six Kalm layout cases also passed using the packaged compiler and
`view_layout_test.exe --sources` on the current equivalents. Under
`captures/guided-rt`, these are Kalm stream mesh 9521, layout pixel
11207, ambient compute 11332 and layout vertex 10234, 10212 and 1106.
The last case correctly rejects a shader without the View.

#### Paired gameplay checks

Use the extracted preview, fixed 2× frame generation, Performance and
4K output. For each route use `CheckVegetation=1` and a fresh `DumpFolder`.
The first three floats in each sample of `leaf_N.bin` give the packed,
visible and filtered distances. The last word flags which textures were
tested and the hard sun outcomes. Compare these on the same rays, including
candidates the alpha test rejected. Run
`python tools/measurements/vegetation_depth.py FOLDER FIRST LAST --native`
for each interval. Pool counts over the selected views. A match is within
1% of the visible distance. Repeated observations include the same blades.

| Location and mode | Checks | Tested rays | Packed → native | Too close |
| --- | ---: | ---: | ---: | ---: |
| Corel PT | 43 | 821,932 | 85.40% → 99.13% | 5.70% → 0.12% |
| Grasslands full RT | 54 | 2,775,137 | 81.78% → 98.16% | 0.88% → 0.41% |
| Grasslands RT shadows and AO | 18 | 621,742 | 81.20% → 97.71% | 1.36% → 0.65% |
| Gongaga PT | 44 | 475,098 | 77.91% → 85.42% | 2.99% → 4.52% |
| Costa del Sol PT | 34 | 0 | Palm and wall control | — |

At the default 0.40 cutoff, 158 of the 159 checks with eligible rays
improved and one tied. The camera recovered 717,660 matches and lost
11,676. In Gongaga at 5–10 m, agreement reached 94.53%. Beyond 20 m
it improved from 78.56% to 83.30%, but too-close hits increased from
4.62% to 7.25%. The latter is still open. No comparison here measures
whether the geometry follows every wind animation.

Game sessions and check numbers on the test PC, with the poses in order.
Stationary windows finish two seconds before the screenshot and cover
up to nine seconds. Pans leave out the first second and the final 0.4 s.

* `nr31-pt-corel` uses the Chapter 7 pickup route, heading −66°, pitch
  −14°, pans, a short approach, a closer pair of sweeps and a retreat.
  Checks 68–76, 80–83, 86–89, 108–116, 120–123, 127–130, 152–160.
* `nr31-rt-field` starts at −141° and −10°, turns to −110°, then walks
  four seconds toward −141°. Checks 65–72, 85–93, 115–123, 160–168,
  172–176, 179–183, 193–201. Also reload 0.50 for 130–138 and original
  dithering for 145–153. The former improved on all nine checks and the
  latter left all camera rays on the packed mask. Both are excluded above.
* `nr31-sun-meadow` holds the starting view and walks forward for four
  seconds. Checks 57–65 and 81–89. Its separate sun pass bound the
  textures 3,412 times with nine calls pending during startup.
* `nr31-pt-jungle` starts at 35° and −10°, turns to 5°, returns to 35°,
  walks four seconds, pans and backs up two seconds. Checks 62–70, 80–88,
  110–118, 122–125, 128–131 and 147–155.
* `nr31-pt-coast` uses the promenade, headings −32° and 157°,
  pans across the plaster and returns. Checks 73–81, 96–104, 108–111,
  115–117 and 132–140. Zero opacity uploads.

Across all 757 recorded checks including startup, streaming, the walks and
setting changes, no untagged distance changed among 84,909,729 valid camera
samples. No untagged sun outcome changed. No descriptor request was rejected.
The extra hard sun test starts 1 cm from the receiver and omits the live
surface offset, normal and sun disc. It changed blocked state less often
in fixed views. For consecutive checks with game distance within 0.1% and
a tagged sun candidate in either check, the Grasslands went from 17.42%
to 10.33% over 659,569 pairs, Corel from 7.35% to 6.67% over 148,031 and
Gongaga from 2.72% to 2.54% over 103,001. In shadows and AO mode the
auxiliary test has no sun direction, so only the binding and depth are known.

#### Changing regions without a restart

In `nr31-travel`, load the four saves through the in-game Load menu
in a single PT process. Keep this separate from the fresh launches.
This exercise covers save loads only.

| Stop | Checks | Packed → native |
| --- | --- | ---: |
| Corel | 61–69 | 85.90% → 99.01% |
| Gongaga, then walk | 131–139, 158–166 | 87.65% → 89.16%, 75.26% → 84.65% |
| Grasslands, then walk | 217–225, 248–256 | 83.02% → 96.61%, 82.55% → 98.51% |
| Costa del Sol | 309–316, 339–347 | No grass tags with both chains resident |
| Corel again | 397–405 | 85.80% → 98.94% |

The run used five uploads and 12 immutable views. There were 61 calls
before the first texture was ready. During the Costa pan the fit pass
rejected one binding and used the packed mask. The counters do not
identify the reason. No direct-light binding was rejected and no heap
filled. All 54 eligible checks improved. Across all 415 checks there
were no untagged changes among 49,845,502 valid camera samples.

#### Dense meadow timing in 0.1.8

For `nr31-meadow-cost` use the same extracted add-on in PT Performance,
4K output, 1920 × 1080 input with RR, and fixed 2× generation. Change
only `NativeVegetation` between arms. Clear the diagnostic folder setting,
face −141°, aim down 19°, walk four seconds and allow nine seconds to
settle. Use seconds 3–23 of each PresentMon recording. Group by rendered
frames, checking that GPU work alternates consistently with generated
frames. Reverse the order in pair two. Camera endpoints varied by up
to 17 cm within a pair and pitch by up to 0.9°.

| Pair | Packed → native, ms per rendered frame | Change | Direct light change |
| --- | ---: | ---: | ---: |
| 1 | 29.191 → 29.766 | +0.575 | +0.255 |
| 2 | 29.363 → 29.413 | +0.050 | +0.271 |
| 3 | 29.314 → 29.971 | +0.657 | +0.356 |

Median paired cost was 0.575 ms. Other passes also varied, including
ambient light. The median rendered rates were 34.11 → 33.60 FPS and
the displayed rates were 68.22 → 67.19 FPS. All 8,136 presentations used
independent flip. Log windows covered 3,955 direct passes without skips
or fit failures. In the three native runs, the difference between the
first and last binding counters included 1,876 direct passes without
a fallback or upload. This is a local GPU cost check for one view.

### Gongaga grass detail and wind in 0.0.9

[Live wind on nearby foliage](#live-gongaga-wind-on-nearby-foliage) follows the offline work.

The previous scene built each prefab at its finest resident detail. In
Gongaga's jungle the game drew four different cuts of the same blade
mesh in one view. Adding extra wind to those blades would move them
away from their actual prepass positions.

#### Matching the captured meshlets

Replay these RenderDoc events with `tools/rdc/rdc_meshdispatch.py` from
the RayTracing folder. For each prepass, set `RDC_SAVEBUF=67108864` and
`RDC_MSOUT=1` together. The inputs and shader output must come from one
replay because batch order varies. Use the same save limit for culling.
Run the following commands from the repository root using the corresponding
event directories and a new local file for each exported fixture.

~~~text
python RayTracing/tools/rdc/verify_grass_lod.py PREPASS CULLING FIXTURE
RayTracing/build/cut_test.exe --grass FIXTURE --gbv
RayTracing/build/cut_test.exe --generated --gbv
python RayTracing/tools/rdc/verify_foliage.py PREPASS --weighted --poses --gpu RayTracing/build/foliage_test.exe
~~~

| View | Frame | Culling, LOD, meshlets, prepass | Placements at levels 0 / 1 / 2 / 3 | Emitted meshlets | Triangles |
| --- | ---: | --- | --- | ---: | ---: |
| Gate | 23568 | 3694, 3727, 3749, 4342 | 0 / 42 / 388 / 2,656 | 13,937 | 760,320 |
| Approach | 25557 | 3642, 3675, 3697, 4260 | 21 / 168 / 386 / 3,356 | 19,013 | 1,039,776 |

The fixture takes its expected level from the emitted meshlet IDs.
Partial cuts are normal after culling. Every emitted blade triangle,
material, UV and projected vertex matched the source mesh at rest.
None of the 7,017 blade placements had a positive wind weight.
This result covers the two captured views.

The verified group `4f0fe1a4038b8541` has 115,357 control points, 27
prefabs and 27 meshes. Prefab 5 uses mesh 5. Its four cuts contain
17, 12, 6 and 5 meshlets with 996, 664, 332 and 268 triangles. The
cuts share the blade material. `capture_cut.hlsl` builds only alternatives
coarser than the finest resident level. An unavailable choice uses the
ordinary cut. The three extra entries are private to placement and do
not change the count of real prefabs or the order of control points.

The error comparison uses the rotated mesh sphere at MeshInfo +32,
the near side of the sphere and its tangent most oblique to the view.
The scale comes from the culling constants at +464, 3325.54 in both
captures. `group_instances.hlsl` compares the projected bound with
MeshInfo +48's limits times this scale. It switches the BLAS and the
corresponding mesh record together. This affects the shared ray scene,
including indirect rays. The opacity policy is unchanged. `GrassLod=0`
restores the previous geometry. `NativeVegetation=0` disables both changes.

The production Place shader matched every captured choice. Repeating
with each coarser residency floor gave zero incorrect BLAS or mask
records across 24,982 placements including repeats. Generated fixtures
also cover a malformed last cut. Both tests had zero GPU validation errors.

#### Weighted wind

Type 0 uses four transforms per key in A, one vector of four normalized
byte weights per deformation index in B, and four local pivots in C.
The animation phase uses the environment clock, prefab speed and prefab
index. Interpolate translation linearly and rotation along the shortest
arc, then apply the camera fade and the rest weight. The prepass at
the gate showed movement on prefabs 10, 12 and 13. The approach showed it
on prefab 7. The largest visible displacement per axis was 5.425 and
0.249 internal pixels respectively. Reconstructing the pose reduced both
errors below 0.001 pixel in the Python reference. Across the two
prepasses the reference checked 6,714,298 vertices. GPU replay of
the four affected prefabs stayed within 0.00059 in clip space and
returned to rest with zero animation bytes. The existing type 1
palm check also passed. These are offline checks for moving foliage.
The live grass change leaves wind animation alone.

At a fixed camera and with the captured meshlets, compare the exact fade
against a shared set of fade weights at all 60 stored animation keys.
The table gives the worst absolute displacement per axis in internal
pixels among the projected vertices in view. Each division count rounds
the fade to its nearest multiple of the reciprocal. At 16 divisions,
prefab 12 needed one moving pose, 13 needed three and 7 needed one.
This does not measure motion between keys, moving cameras, hidden casters
or the cost of updating acceleration structures.

| View and prefab | Rest | 4 divisions | 8 divisions | 16 divisions |
| --- | ---: | ---: | ---: | ---: |
| Gate 12 | 5.764 | 0.777 | 0.042 | 0.042 |
| Gate 13 | 1.041 | 0.605 | 0.536 | 0.171 |
| Approach 7 | 1.629 | 0.546 | 0.542 | 0.002 |

#### In-game depth

Use the [0.1.8 jungle route](#native-grass-sampling-in-018) with
`CheckVegetation=1`, a 0.40 scenery cutoff and no dither. Both sides
read native opacity. Use fixed 2× generation and Ray Reconstruction
at 1920 × 1080 input, 3840 × 2160 output. Full RT uses high quality
for all four effects. The PT control is 0.1.8. The RT control uses
`GrassLod=0`. Each window pools all tested camera rays in its checks.
The label after `nr31-` identifies the local run.

| Mode and run | Checks | Tests | Within 1% | Too close | Too far or miss | Too close beyond 20 m |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| PT `pt-jungle` | 44 | 475,098 | 85.42% | 4.52% | 10.06% | 7.25% |
| PT `gw1` | 42 | 437,683 | 93.75% | 0.45% | 5.80% | 0.67% |
| RT `gwq0` | 42 | 420,094 | 84.57% | 4.84% | 10.59% | 7.05% |
| RT `gwq1` | 41 | 396,559 | 93.65% | 0.43% | 5.92% | 0.63% |

* `gw1` uses checks 61–69, 78–86, 108–116, 120–122, 126–128 and 144–152.
* `gwq0` uses 61–69, 79–87, 109–117, 121–123, 127–129 and 147–155.
* `gwq1` uses 61–69, 78–86, 110–118, 122–124, 128–130 and 146–153.

Streaming and camera endpoints vary. At the fixed 35° heading and −10°
pitch, pair the first nine settled checks in order. Keep a grid location
where either run tested a blade and the two visible depths agree within
0.1%. PT agreement rose from 93.32% to 95.48% on 34,628 paired samples,
with early hits falling from 720 to 130. Full RT rose from 92.39% to
94.94% on 31,004, with early hits falling from 763 to 123. Repeated
samples may see the same blade. These depth tests do not establish
moving-shadow quality or the effect on every Gongaga plant.
To repeat the paired checks from the repository root, run the following.

~~~text
python tools/measurements/vegetation_depth.py captures/nr31-pt-jungle 62 70 --against captures/nr31-gw1 61
python tools/measurements/vegetation_depth.py captures/nr31-gwq0 61 69 --against captures/nr31-gwq1 61
~~~

#### Grass detail cost at the jungle approach

Use the add-on extracted from the 0.0.9 ZIP, native opacity on, no check
dumps and the same PT Performance settings. At the gate face 35°, tilt
down 10°, walk four seconds and wait nine seconds. Time seconds 3–23
with PresentMon. Verify alternating GPU activity from fixed 2× frame
generation. Count intervals between rendered frames. Every present
used independent flip. No direct pass was skipped and no scene check
failed in the four recorded windows.

| Order | Old geometry | Per-clump detail | Difference |
| --- | ---: | ---: | ---: |
| Off then on | 28.943 ms | 30.720 ms | +1.777 ms |
| On then off | 29.816 ms | 29.543 ms | −0.272 ms |

Walk endpoints varied by up to 17 cm per pair. Most of the variation
was in indirect light. The scene construction timer changed by +0.007
and +0.010 ms respectively. Avoid attributing the full difference in
the first launch pair to geometry selection.

A separate timing build kept both cuts available in a single process
and alternated the choice every five seconds using the performance
counter. The camera stayed fixed in the log. Keep seconds 1–4.6 of
each complete interval after warmup. Over six consecutive off/on pairs
the median change was +0.150 ms per rendered frame, ranging from
−0.013 to +1.344 ms. Including the trailing control interval, the
weighted means were 28.966 and 29.296 ms over 861 and 732 intervals.
This isolates steady placement and traversal at one camera. It excludes
first builds, the cost of holding extra meshes and travel. The timer
switch is absent from the ZIP.

### Stationary palm shadow on the promenade wall

Same save and installed build. Force RR on, fixed game FG 2x. In PT use
`wait=12 face=157 tilt=-9 wait=4 big`. At heading 157.0 and pitch -10.0
look for the pointed shadow crossing the plaster above the lamp between
two windows. Check the framing each time. In ordinary gameplay record
pt1, game (enabled=0) and pt2 in one sequence. Use 80 frames per step,
240 settling presents, every=8, scale=1, x0=720, y0=90, x1=2020, y1=830.
The camera held at 219137 -113686 1267. SampleGI confirmed the game control.

Run `python tools/measurements/vegetation_motion.py captures/veg-wall --wall --steps pt1 game pt2`.
After a Gaussian blur (sigma 2 pixels), measure each pixel's 95th minus 5th
percentile over time in 8-bit PQ luma codes. On the 350 by 220 shadow patch,
8,710 pixels varied by more than five codes with game lighting, zero in either
PT take. The 95th percentile across the patch was 0.604, 8.218 and 1.130.
The adjacent sunlit wall stayed under 0.62 on all three takes. The game's
shadow edge moves while the PT one stays nearly fixed. The PT recordings
lasted 7.15 and 7.27 s, the game 4.46 s. These are different wind phases.
Use this test alongside the silhouette checks and a direction-of-motion
comparison. Noise alone could also increase the range. Confirm the actual
caster in a diagnostic build before attributing it to a particular mesh.

### Replaying the palm deformation

For the two Costa del Sol frames, dump the indicated masked prepass with
`tools/rdc.sh RayTracing/tools/rdc/rdc_meshdispatch.py`. Set `RDC_FILE` to the
capture, `RDC_OUT` to a private output folder, `RDC_EIDS` to the event,
`RDC_SAVEBUF=67108864` and `RDC_MSOUT=1` together. Replaying a frame twice
can give different meshlet orders even with identical camera constants.
Use a single dump for both inputs and post-transform data.

Build with `./RayTracing/build.ps1 -Target foliage_test` and close the game.
From the repository root run the following with the analysis Python for
each dump, pointing to its event folder.

```text
python RayTracing/tools/rdc/verify_foliage.py <event-folder> --poses --gpu RayTracing/build/foliage_test.exe
```

The Python reference checks the emitted triangle indices against the packed
meshlets and every type 1 vertex against the prepass. The GPU
test runs each prefab with measurable wind, including its unindexed vertices.
It runs a second time with zero accessible animation bytes to check that
the rest pose survives. Both use the captured environment clock, instance
rotation, primitive sphere and camera-dependent fade. Fail if any component
of the clip position differs by 0.1 or more or the reference never moves.
Counts include repeated vertices at meshlet boundaries.

| Frame and event | CPU entries | GPU entries | Indexed with positive fade | Max clip error at rest | Max after correction, CPU and GPU |
|---|---:|---:|---:|---:|---:|
| Street 19959 / 3848 | 585,011 | 275,802 | 21,814 | 47.669 | 0.00684 |
| Beach 17881 / 3679 | 16,541 | 16,541 | 3,140 | 6.488 | 0.00134 |

Street element 2 prefab 3 had eight distinct nonzero weights among ten
instances. Prefab 4 had one among four. A single animated pose shared by
every instance would bend distant trees that the game leaves still.
At 1920 by 1080 internal resolution, the worst in-viewport displacements
from the game for these two prefabs were 1.50 and 1.80 pixels at rest.
Rounding the weights to quarters reduced those to 0.29 and 0.41 pixels.
Exact weights kept both below 0.001 pixels. These samples include occluded
vertices. Simulating every stored key at these fixed cameras raises the
worst rest error to 6.02 pixels on the street and 9.09 at the beach.
Quarter steps leave up to 1.00 and 0.98 pixels respectively. Sixteenths
leave up to 0.24 and 0.28. The prepass union for street prefabs 3 and 4
has 22,880 and 61,280 triangles respectively, across all their drawn detail
levels. The renderer may choose a different cut. This gives no bound on popping
as the camera moves. Keep the original geometry available for zero weight
and test pose selection in motion before considering a shared approximation.

This verifies an offline shader. The live renderer still builds the static
environment. Type 0 deformation, off-camera casters, BLAS update cost,
lighting and motion in the game remain open.

### Refit test for masked wind

Use the street event from the previous test with the matching mask textures
from `rdc_textures.py`. Build `foliage_refit` with the RayTracing build script.
From the project root run this for prefabs 3 and 4 separately. Repeat
with `--time` for timings. Close the game and run one test at a time.

```text
python RayTracing/tools/rdc/foliage_refit.py captures/veg-verify/post/eid_3848 captures/guided-rt/street-masks --prefab 3
```

The test groups the union of emitted meshlets by material. Each placement
with a positive wind weight gets an independent BLAS with that geometry.
The renderer's alpha test uses the captured half UVs and BC4 masks. One
384 by 384 orthographic grid per placement looks down the local Z axis.
The grids isolate the crowns and exclude surrounding objects. This tests
the geometry that would cast a shadow. It does not simulate sunlight on
the promenade wall.

Start at rest, then update in place to the captured phase and through
240 more updates over a cycle. Check at the start and at each quarter.
Compare positions with Python, and the nearest masked hits with a fresh
build of the same deformed vertices. Require motion, holes through the
masks, matching hit IDs, less than 0.01 cm difference in hit distance
and identical results when the phase repeats.

| Street prepass | Prefab 3 | Prefab 4 |
|---|---:|---:|
| Independent poses | 8 | 1 |
| Triangles per pose | 22,880 | 61,280 |
| Rays per checkpoint | 1,179,648 | 147,456 |
| Rest hits with all cards opaque | 574,944 | 62,755 |
| Rest hits with masks | 472,405 | 60,978 |
| Hit or miss changes from rest | 13,360–34,599 | 475–698 |
| BLAS / positions / scratch, MiB | 10.58 / 6.28 / 7.03 | 3.53 / 2.10 / 2.35 |
| Deform and refit, ms | 0.163–0.171 | 0.135–0.144 |
| Deform and rebuild, ms | 0.621–0.643 | 0.467–0.480 |

Across both prefabs, maximum vertex error was 0.000244 cm. All five checks
agreed exactly on hit distance and IDs and the return to the same pose.
The timing ranges are four medians of 51 GPU measurements per method,
alternating refit, rebuild, rebuild, refit twice on an RTX 5070 Ti with
validation off. Both use the same update-capable fast-trace flags.
Separate ray queries on the two variants took 0.250–0.290 ms for prefab 3
and 0.028–0.029 ms for prefab 4. These isolated measurements exclude
capture, pose selection, top-level builds, lighting and the game's other
work. They cannot predict frame cost in dense vegetation.

Add `--base captures/guided-rt/street-groups/eid_12588` to change only
the meshlet selection to the base pass. Check the camera, group position,
control points and all eight geometry and animation streams for equality
first. Both passes use the same palm data. The masked prepass indexes the
offset buffer at four words per batch, the base pass at one.

Street element 2 had 7,131 unique meshlet instances in the prepass and
3,873 in this base pass. They shared 3,870. Two moving placements of
prefab 3 (65 and 68) and the only moving placement of prefab 4 (84)
were absent from this base draw. Looking at the fade alone would go too
far in the other direction. Of the 21 placements of prefab 4 in the group,
18 had positive weights. Seventeen of those had centres behind the camera.
Use the base pass as a possible source for the streams. Check caster
selection separately in the actual scene, including off-screen shadows.

With the same prepass placements, the base pass union reduced prefab 3
to 21,369 triangles and prefab 4 to 43,529. Both still matched their fresh
builds at all five checkpoints. The rest silhouette of prefab 4 covered
58,123 samples instead of 60,978. A cheaper build can change coverage
even with exactly the same control points, masks and wind weights.

### Base pass motion inputs

Dump event 12588 of frame 19959 with the same settings as the prepass.
Run `verify_foliage.py` on its own event directory. This shader emits
100 bytes per vertex. Its last two float4 values give current and previous
clip coordinates for the moving vertices. Both are zero on the rigid ones.
The previous pose uses the previous environment clock at View +2776,
the previous pre-view translation at +2064 and matrix at +1584. The two
poses use the same fade.

Of 240,493 type 1 entries, 7,292 had motion inputs. The largest absolute
clip errors were 0.00391 current and 0.00342 previous. Substituting the
current time for the previous one raised the latter to 0.764 and failed
the check. With the camera held at its previous transform, the estimated
wind displacement over 8.34 ms for 5,532 in-view entries reached 0.016
internal pixels at the 95th percentile and 0.092 at maximum. This confirms
that motion reaches the vertex outputs. The final pixel velocities, RR
history, and the live ray geometry still need separate checks.

### Wind descriptors in live play

With the diagnostic lighting build, use `tools/drive.py open` on the Costa
promenade save in PT with `--addon build/CombinedLighting/FF7RebirthMods.addon64`
and `--ini FrameLimit/DynamicFG=0 InspectMeshViews=4 LogSeconds=1`. Use these
steps in order in one gameplay session.

```text
fronds wait=12 face=-32 tilt=10 wait=6
wall face=157 tilt=-9 wait=8
return face=-32 tilt=10 wait=7
```

Mode 4 leaves normal UV decode active. For base pass container digest
`02fee41a3fe1dd139a7688e274a1609b`, it looks up the CPU mirror of the
three descriptor tables when the game draws and again before replay.
At submission it checks the replay views against the registered view
records and resource generations. It never reads wind data on the GPU.
`wind_views_test` checks changed bindings, lifetime reuse, missing views
and the pass and shader filters without a game or GPU.

On the December 29 route all 76 sampled reports across five referenced
groups had all three bits set. Palm group `a5196a80fd778f3e` had 31
reports from presents 2315 through 6065, all at element 2 with identical
records. The three views started at zero. All were sparse resources.

| Register space | Reported view | Capacity in bytes |
|---|---|---:|
| 2 | Structured, 6 entries of 144 bytes | 864 |
| 9 | R32 typeless, 2,211,840 words | 8,847,360 |
| 12 | Structured, 372,433 entries of 4 bytes | 1,489,732 |

These match the RenderDoc input sizes. For the two structured views the
logged size packs stride in the high 32 bits and count in the low 32 bits.
For space 9 it is a word count. Recheck units for any other view layout.
In particular the prepass capture did not report a read of animation A
for element 1 even though the live base pass has a registered view there.
Registration alone cannot tell which pages have valid data. Check the
game's actual references and residency before staging samples. This run
verified descriptors only. The installed lighting build still casts
static palm shadows.

### Testing the palm samples at the base pass

Build `wind_views_test` and `wind_probe_test` in the RayTracing build.
Run the former directly, then from the repository root run
`python RayTracing/tools/rdc/test_wind_probe.py captures/veg-verify/base/eid_12588`
with the analysis Python. This uses the private Costa base pass dump.
The Python side prepares the survey header and computes the expected
answer from the captured meshlets, clock and view. The D3D12 test uses
GPU validation and the same compute pass as `InspectMeshViews=5`. It also
checks rejection of a different fingerprint, an unreferenced group and
an invalid batch, and checks for writes outside the four output words.

The reference has 7,292 indexed vertex occurrences after distance fade
and a maximum displacement of 4.4113 cm. Repeated meshlet vertices count
each time. The GPU returned 7,292 samples, zero failures and 4.411 cm.
For live comparisons, expect the peak to vary with time and the counts
to vary with visibility. The probe reads only the two current frame
samples for active references. This measures the displacement available
at that draw. It cannot establish sparse page residency. Tests with
`CheckAccessFullyMapped` on the structured and raw loads lost counts
even on fully allocated fixture buffers, so the probe does not use that
signal. A zero from an unmapped page can still look like a valid sample.

Check a single Costa mode 5 session with
`python RayTracing/tools/rdc/check_wind_log.py captures/veg-verify/base/eid_12588 path/to/ReShade.log`.
It checks descriptor stability, sample counts and the largest possible
displacement across all twelve captured frames (70.326 cm including
rounding tolerance). It also requires distinct peaks at a repeated
reference count. Equal counts can come from different meshlets, so
repeat this with a still camera before attributing changes to wind.

On December 29 the mode 5 run with the same three camera steps gave
26 stable descriptor reports, 877 probe reports and 805 active presents.
All 6,046,579 indexed references passed the sample checks. Use `--holds`
to group consecutive windows with the same logged camera. It drops the
first window after each change and requires at least two more. Positions
and angles are rounded in the log. The two frond views had different
angles, so use each as its own motion check.

| Heading and pitch | Settled windows | Samples per report | Peak displacement per report |
|---|---:|---:|---:|
| 24.4, −10.0 | 30 | 542 | 0 cm |
| −31.9, 10.4 | 9 | 18,652–19,178 | 1.551–67.805 cm |
| 156.5, −9.0 | 10 | No reports | Unknown |
| −32.6, 8.5 | 9 | 18,231–18,758 | 0.656–67.592 cm |

All 95 peaks in the first frond hold differed, as did all 92 in the
return hold. The wall view lost the base pass reports entirely. A cache
refreshed only when this group appears in the base pass would have no
new poses there. A nonzero reference count alone also cannot establish
motion, as the first view shows.

### Identifying the sunlight blocker

Use `InspectMeshViews=6` with `DumpFolder`, `CheckStep=4` and the Costa
wall view above. Keep the sun and camera still. Each `caster_N.bin`
has the check image's two little-endian uint32 dimensions, followed by
four float32 values per sample in row order. XYZ is the world origin
of the nearest blocking instance. The last value is the usual mesh tag
(low three bits 6 for an environment mask), zero for a clear ray and
−1 for sky or no recent sun. Match the file number to the check
picture line and check the camera and sun in the log. The normal
camera depth statistics still run.

This diagnostic starts at the raster surface with a 1 cm minimum ray
distance and traces one ray in the most recently observed sun direction.
It uses the scene's caster mask, face culling and opacity tests. It can
hit the receiver itself and does not reproduce the renderer's bias,
soft shadow sampling or reconstruction. Use it to locate candidate
casters in a steady view, then compare to the picture and an adjacent
unshadowed area. A recorded origin can match more than one placement.

Run `python RayTracing/tools/rdc/caster_placements.py captures/veg-verify/base/eid_12588 <caster-files>`.
It lists the most frequent origins in the 4K wall box (940, 235)
to (1290, 455) and all street group placements within 0.125 cm of
each. Use `--box 1700 230 1910 415` for the plaster control. Adjust
both boxes for camera drift. Use 1920 by 1080 internal resolution
and a 480 by 270 grid for direct comparison.

On December 29 the PT run held the camera at 219140 −113680 1267,
heading 157.5, pitch −10. The logged direction toward the sun was
(−0.038, 0.865, 0.500). Template matching against the earlier wall
still put the shadow 18 pixels left at 4K (correlation 0.996), so the
boxes were (922, 235, 1272, 455) and (1686, 230, 1896, 415).
In checks 57–69 the shadow box had 446 to 452 blockers among 1,232
samples each. **All 5,832 were masked hits on a single origin matching
point 18, prefab 1** of street group `a5196a80fd778f3e`. All 7,774
control samples were clear. The 442 always-blocked samples had a median
8-bit grayscale level of 74 in the SDR still against 127 for the 773
always-clear samples in the same box. This identifies the traced caster
for the wall test. The earlier live wind probe measured prefab 3.

Point 18 was absent from both street meshlet dumps used above. Two
other placements of prefab 1, points 9 and 35, supplied triangles.
Use the following to test a proxy for the caster in isolation.

```text
python RayTracing/tools/rdc/foliage_refit.py captures/veg-verify/post/eid_3848 captures/guided-rt/street-masks --prefab 1 --costa-wall
```

This uses point 18's rotation, fade estimated from the logged wall view
(0.8563), and parallel rays toward the sun. The phase starts at the
captured street clock. Of 147,456 rays, 991 to 1,122 changed hit state
from rest at the four phases with the 34,479-triangle prepass union.
Refit and fresh builds agreed on every hit, depth and ID, including
the return to the initial phase. With `--time`, median refit cost was
0.132–0.141 ms against 0.412–0.418 ms to rebuild on the RTX 5070 Ti.
With `--base captures/veg-verify/base/eid_12588`, 15,038 triangles
also passed. The ray grids fit each union independently. Neither proxy
measures coverage of the complete caster or the cost of animating the
scene. In particular, 45 of the group's 52 prefab 1 placements had
positive fade at the wall. Updating all of them would include many
that never shadow this view.

### Testing the complete street palm mesh

Use the culling chain from the same capture as the street prepass.
The meshlet cut is what the renderer selects at the streamed level of
detail, including geometry the camera did not see. With the game closed,
build `cut_test`, `wind_probe_test` and `foliage_refit` in RayTracing.
From the repository root, using the analysis Python in PowerShell, run

```powershell
$env:CHAIN = '2954,2996,3018'
python RayTracing/tools/rdc/export_cut_reference.py captures/guided-rt/street-groups captures/veg-verify/cut.json
Remove-Item Env:CHAIN
RayTracing/build/cut_test.exe captures/veg-verify/cut --gbv
python RayTracing/tools/rdc/foliage_refit.py captures/veg-verify/post/eid_3848 captures/guided-rt/street-masks --prefab 1 --costa-wall --cut captures/veg-verify/cut
python RayTracing/tools/rdc/test_wind_probe.py captures/veg-verify/base/eid_12588
```

On December 29 the GPU matched the independent cut on all 8,528
meshlets in 30 meshes across four groups. Group 2 contained 4,255.
Its prefab 1 used two meshes at mip 0. The test keeps their separate
material records and checks the vertices against the meshlet bounds.

| Mesh | Meshlets | Triangles | Vertex indices inclusive | Animated corners |
|---|---:|---:|---|---:|
| 2 | 1,128 | 50,344 | 93,731–142,832 | 48,769 |
| 3 | 254 | 9,591 | 177,560–182,941 | 1,320 |

The meshlets together referenced every vertex in these ranges and
all 10,257 animation offsets. Of 179,805 corners, 50,089 moved. In the
same isolated sunlight test, the complete mesh blocked 19,105 rays at
rest versus 19,509 with masks disabled. Between 619 and 705 rays changed
hit state with the wind. All five refits agreed with fresh builds on
hits, depth and IDs. The largest vertex component error compared to the
CPU was 0.000122 cm. These rays fit the whole tree, not the wall crop.
In a separate `--time` run the two median refits took 0.142 and 0.145 ms
versus 0.459 and 0.456 ms to rebuild. The update-capable BLAS used
3,618,048 bytes, its positions 2,157,660 bytes and scratch 2,412,800
bytes. These costs exclude building the scene and drawing the frame.

### Staging the clip for an off-screen caster

`InspectMeshViews=7` tests the two index ranges above and the twelve
frames beginning at byte 1,578,624 of animation A. The CPU requires the
known descriptor layout and a complete group with the matching triangle
counts. The GPU also checks the group fingerprint and prefab metadata.
Only position deltas are needed. Three half components padded to eight
bytes and the two index runs occupy 1,202,608 bytes in total. A second
dispatch copies these bytes to the retained half of the allocation only
when three checksums match. The test reads both halves back and compares
every word with the CPU reference. Flipping one bit of either input in
separate runs left the destination untouched.

Run `python RayTracing/tools/rdc/check_wind_log.py captures/veg-verify/base/eid_12588 path/to/ReShade.log --cache`.
State 0 means skipped, 1 means the data failed verification and 2 means
the GPU copied a matching clip. The checksums test the contents observed
at that draw, without making any claim about future residency. No
descriptor needs to survive the draw's command list. This mode does
not yet connect the retained data to a live acceleration structure.

The December 30 PT run used the promenade save, fixed 2x game frame
generation, one-second log windows and these camera steps.

```text
fronds wait=12 face=-32 tilt=10 wait=7
wall face=157 tilt=-10 wait=8
```

Of the first 39 reports, 25 had no active geometry and 14 had the
coarse pair of meshes (3,568 and 72 triangles). All skipped staging.
The next 544 reports, from presents 2,430 through 4,818, had the full
pair (50,344 and 9,591 triangles). All matched the three reference
checksums. All 20 sampled descriptor reports had stability mask 7.
The last report preceded the settled wall view, so a renderer must
keep the verified clip and advance it with the current view's clock.
Repeating the copy for every observation was intentional in this
diagnostic. A runtime implementation can stop after validation.

### Matching the clip to the live triangles

In `InspectMeshViews=8`, the verified clip stays in the work buffer
after the first successful readback with stable descriptors. The index
map belongs to a particular geometry generation and is retired with it.
The order of meshlets may change between builds. Once the position pass
has checked the triangles and before the UV pass reuses the index storage,
`WindMap` converts the three source vertex indices of each triangle to
indices into the two adjacent runs in the cache. This adds 719,220 bytes
to each matching generation. The GPU reports the count and two checksums
per mesh. The checksums preserve winding and allow a different order of
triangles within the same mesh. A stale decode or failed check leaves
the map unverified. The normal UV and mask records stay in use.

Build `wind_map_test` and add `--map-test RayTracing/build/wind_map_test.exe`
to the complete cut command above. The GPU test puts the two meshes
in separate pieces in reverse memory order, with a nonzero group prefix
and a nonzero request slot. It compares all 179,805 indices with the CPU
reference, checks the untouched UV input and surrounding memory and
repeats with the triangles reversed inside each mesh. Both the base and
shadow shaders passed with GPU validation, including a stale decode,
wrong fingerprint, invalid destination and out-of-range source vertex.

For a mode 8 session use the same route as mode 7 and run
`python RayTracing/tools/rdc/check_wind_log.py captures/veg-verify/base/eid_12588 path/to/ReShade.log --map`.
This requires the matching clip publication and a verified triangle
map. These tests check the inputs to an animated build. They do not
measure shadow motion on the wall.

On December 30 the PT run verified all 59,935 triangles at present
2,414. After 44 skipped cache reports, the GPU published the clip at
2,420, with zero rejections. When the geometry was decoded again at
4,693 as the camera turned toward the wall, the replacement map
matched both pairs of checksums. There was no second clip publication.

In RT, turning directly to the wall after 12 seconds, the two maps
verified at 2,362 and 3,914. The GPU published identical clips at
2,367 and 2,368. Recording stops when the CPU sees the first successful
readback, so another copy can already be in flight. The settled camera
was at 219137 −113687 1267, heading 156.9, pitch −10.0.

### Posing the wall palm

`InspectMeshViews=9` takes the verified clip and triangle map from mode 8.
It changes only point 18 of group `a5196a80fd778f3e`. The other 51 copies
of prefab 1 still share their original geometry. Until the clip, decoded
map, UVs and mesh records are available, this placement also uses the
original. The standalone depth check lacks the game's animation clock
and stays static.

For each lighting scene the compute shader reads the game view, placement
and primitive parameters, evaluates the fade and interpolates the twelve
animation frames. It writes 59,935 triangles in two meshes, copies their
UVs and redirects the mask and albedo records. Each scene region has its
own output, scratch space and BLAS. This diagnostic builds from scratch
and uses the original visibility decision. It does extra work even when
the placement gets culled.

Build `wind_pose_test` and run from the repository root with local data.

```
python RayTracing/tools/rdc/foliage_refit.py captures/veg-verify/post/eid_3848 captures/guided-rt/street-masks --prefab 1 --costa-wall --cut captures/veg-verify/cut --pose-test RayTracing/build/wind_pose_test.exe
```

With GPU validation, all four phases matched the CPU reference within
0.000122 cm per component. The test places the two source meshes in
reverse order with a gap. It checks every destination UV, both pairs of
records and preservation of source positions and clip data.

Repeat the mode 8 route with mode 9 and run the same log check with
`--pose` in place of `--map`. This also requires repeated build recordings
after the inputs were available. The reports are sampled every 120 presents
at most. They cannot prove the instance survived culling or the shadow
moved. Compare stationary wall recordings with the original lighting and
static traced controls for that.

The wall report also fits a mean, sine and cosine at the recorded
timestamps for each blurred pixel. The largest nonconstant component
of the captured XYZ offsets is the second harmonic. Prefab 1 sways
twice in 12 frames at 59.9401 × 0.05 frames per second, giving a
2.002 s period. In the static PT, game and repeat PT controls above,
the 95th percentile amplitude on the shadow was 0.067, 3.241 and
0.095 codes. The sunlit patch measured 0.039, 0.071 and 0.050.

With a step named `game`, the report compares the complex amplitude
maps on the shadow. The absolute normalized inner product allows a
single phase shift across the entire patch. It ranges from zero to
one, where one means identical patterns up to that shift and a
gain. Reversing time conjugates one map. Similar forward and reversed
scores cannot resolve direction, especially if the whole shadow sways
in phase. Disregard scores near the noise floor and check camera
alignment before comparing. The original PT controls scored 0.082 and
0.128 forward, 0.010 and 0.052 reversed.

On December 30, mode 9 at heading 156.9 and pitch −10.0 recorded 24
pose reports across two geometry generations. The same 80-frame sequence
gave the following results.

| Measure | PT first | Game | PT repeat |
|---|---:|---:|---:|
| Pixels spanning over five codes on the shadow | 2,360 | 9,341 | 2,093 |
| Shadow p95 span | 3.253 | 8.678 | 3.101 |
| Shadow p95 amplitude at 2.002 s | 1.043 | 3.240 | 1.052 |
| Sunlit p95 amplitude at 2.002 s | 0.040 | 0.023 | 0.048 |
| Similarity to game, forward | 0.610 | — | 0.608 |
| Similarity to game, reversed | 0.497 | — | 0.499 |

The traced shadow now varies at the expected frequency on both takes.
Its amplitude remains lower. Check the raw shadow before reconstruction,
the amount of penumbra and the deformation at the shadow pass before
changing the fade. The phase fit allows latency and does not establish
synchronization with the visible tree. Keep this diagnostic opt-in.

### Measuring motion across the edge

Repeat the wall sequence in RT, naming the two traced steps `rt1`
and `rt2`. Keep the same reconstruction, field of view, resolution,
crop and settling times. Run modes 8 and 9 separately.

```text
python tools/measurements/vegetation_motion.py captures/veg-rest-rt captures/veg-pose-rt --wall --align-wall captures/veg-wall --steps rt1 game rt2
python tools/measurements/vegetation_motion.py captures/veg-wall captures/veg-pose --wall --align-wall captures/veg-wall --steps pt1 game pt2
```

Register each run by translation using only its game control. Check
the stills for drift and perspective changes. Reject a match on the
search boundary or below 0.95 correlation. The RT controls at headings
157.9 and 158.2 shifted −31 and −42 pixels horizontally. Correlations
were 0.989 and 0.987. The mode 9 PT run shifted +3 pixels (0.998).

| RT sequence | First | Game | Repeat |
|---|---:|---:|---:|
| Mode 8 shadow p95 span | 0.700 | 8.671 | 0.885 |
| Mode 9 shadow p95 span | 3.084 | 8.833 | 3.815 |
| Mode 8 shadow p95 amplitude at 2.002 s | 0.088 | 3.018 | 0.086 |
| Mode 9 shadow p95 amplitude at 2.002 s | 1.071 | 3.280 | 1.322 |

To reduce sensitivity to a softer edge, integrate each vertical strip
from y = x − 63 through x + 17 in the registered shadow patch for
x = 65 through 154. Divide by the mean contrast between the first
and last seven rows. Fit the same 2.002 s component. For one moving
edge with fixed plateaus the result is the equivalent vertical travel
in pixels from centre to peak. Multiple overlapping leaves, changing
brightness and an edge leaving the strip can bias it. The synthetic
test recovers three pixels for both a sharp edge and a 16-pixel ramp.

The six columns below give the median amplitude for successive groups
of 15 strips on the first take.

| Run | 65–79 | 80–94 | 95–109 | 110–124 | 125–139 | 140–154 |
|---|---:|---:|---:|---:|---:|---:|
| RT mode 8 | 0.03 | 0.03 | 0.03 | 0.02 | 0.05 | 0.09 |
| RT mode 9 | 0.32 | 0.31 | 0.37 | 0.57 | 0.76 | 1.16 |
| Game in RT mode 9 run | 3.23 | 2.01 | 0.81 | 1.20 | 3.20 | 3.68 |
| PT mode 9 | 0.30 | 0.26 | 0.16 | 0.35 | 0.53 | 0.86 |
| Game in PT mode 9 run | 3.08 | 2.71 | 0.82 | 1.01 | 3.15 | 4.01 |

The shortfall survives contrast normalization in both renderers.
It varies across the edge. A single gain on the animation would
overshoot some parts before bringing others into agreement.

### Sampling the moving caster

Use `InspectMeshViews=10`, `CheckStep=4`, `LogSeconds=1` and a dump
folder. Record the wall sequence as above. Mode 10 requests additional
checks during the recording, including its settling time. It skips a
check if it would have to build a separate scene without the game's
clock. Confirm the clip, map and repeated pose recordings with
`check_wind_log.py --pose`. Inspect the camera log and select consecutive
caster pictures during one steady traced step. Use the logged capture
frame numbers because disk writes occur in batches.

Invoke `caster_placements.py` as for mode 6, with the images in numerical
order, the registered 4K box and `--wall`. The check rejects missing
samples, unexpected blockers and images outside the sequence. It counts
grid sites that switch between clear and blocked, including a separate
count for sites blocked in 10% to 90% of pictures. Each sample is a
single ray toward the centre of the sun from the raster surface. It
excludes the sun disc, lighting accumulation and reconstruction. It
still includes projection jitter and depends on the sampling grid.

In the static mode 6 reference above, 17 of 1,232 sites switched at
least once and 12 were in the 10% to 90% range across 13 pictures.
There were 6.17 changes per adjacent pair on average. Compare similar
sample counts and account for the sampling interval and framing.

On December 30 the mode 10 PT route held at 219140 −113679 1267,
heading 157.6 and pitch −10. The registered shift was −20,0 (0.992).
The box was 920 235 1270 455. Add a step named `fresh` with
`rr_fresh=1` after the first PT step. This resets the reconstruction
history every present. Use the same crop, 80 frames, stride and settling
time in all four steps. The game control follows `fresh`.

| Measure | First PT | Fresh history | Game | Repeat PT |
|---|---:|---:|---:|---:|
| Caster pictures | 56–68 | 94–106 | — | 136–148 |
| Hard-shadow sites that switched | 77 | 76 | — | 74 |
| Sites blocked in 10% to 90% of pictures | 66 | 64 | — | 63 |
| Shadow p95 span | 3.126 | 6.563 | 8.765 | 3.530 |
| Sunlit p95 span | 0.318 | 1.120 | 0.419 | 0.510 |
| Shadow p95 amplitude at 2.002 s | 1.023 | 1.696 | 3.192 | 1.201 |
| Rightmost strip group amplitude (pixels) | 1.10 | 2.48 | 3.97 | 1.50 |
| Cycle similarity to game | 0.654 | 0.746 | — | 0.674 |

Every blocked sample in these windows matched point 18. Its hard shadow
changes on the wall with or without reconstruction history. Resetting
history recovers some motion in the final image but increases variation
on the sunlit surface. Keep normal history for play. Check the inputs
to reconstruction and the game's own shadow deformation separately
before attributing the remaining difference.

### Sharing palm poses

`InspectMeshViews=11` tests four shared strengths for the Costa palm
clip. The phase is common to prefab 1. Rotation and fade remain specific
to each placement. Round the fade times four to the nearest integer,
breaking ties to even. Zero keeps the static BLAS. The others select
25%, 50%, 75% or 100% of the interpolated offsets. The pose dispatch
writes all 97 placement entries, leaving zero for the other prefabs.
Place reads the entries only for points retained by the original cull.
Modes 9 and 10 use the same table but write only point 18's exact pose.

This bounds the number of extra builds at four per lighting scene for
this group. Each has 59,935 triangles. The builds reuse scratch space
in sequence. On the test GPU each scene region reserves four times
3,618,048 bytes of BLAS, 2,157,660 bytes of positions and 719,220 bytes
of UVs, plus one 2,412,800-byte scratch range and small tables. These
come out of the existing pools in both regions. A fixed set of four
costs the same to build even when only one strength is selected.

Run `python RayTracing/tools/rdc/wind_sharing.py captures/veg-verify/post/eid_3848`.
The sweep rotates the wall camera by half a degree at a time through
one turn at pitch −10. It includes every placement, even those behind
the camera. At heading 157.5, the 52 placements split into 7 static
and 4, 2, 9 and 30 at the increasing strengths. Count all changes in
selected pose with the wind clock held still. Multiply the largest
absolute fade error and the largest change in that error by the peak
offset in the clip (21.3844 cm). These are local geometry bounds.

| Animated poses | Poses selected per view | Switches in one turn | Max error (cm) | Max step error (cm) |
|---:|---:|---:|---:|---:|
| 1 | 1 | 102 | 10.692 | 21.276 |
| 2 | 1–2 | 200 | 5.346 | 10.654 |
| 4 | 1–4 | 402 | 2.673 | 5.314 |
| 8 | 2–8 | 796 | 1.336 | 2.621 |
| 16 | 2–14 | 1,594 | 0.668 | 1.297 |

More levels shrink the jumps but increase their frequency. The figures
do not establish that the steps are visible. Check turns and moving
shadows before considering any of these approximations for play.

The `--pose-test` command above now runs the exact and shared shaders
at the four wall clocks, then again facing 90 and 270 degrees. The GPU
test checks all 97 table entries and runs the production placement
shader on two synthetic visibility blocks. Point 9 is deliberately
culled. The other 96 descriptors must retain their order, mask, flags,
record offsets and BLAS addresses, including a carry across 4 GiB.
All twelve cases passed with GPU validation. Maximum position component
error against the selected pose was 0.000122 cm. This tests the shader
against its intended weights, separate from the approximation above.

On December 30 in PT the clip verified twice and the map verified
across two generations. The route logged 43 pose reports, including
the return from the street view. At heading 157.9 and pitch −10 the
registered wall shift was −30,0 (0.990). Shadow p95 amplitude was
0.568, 3.223 and 0.651 codes for PT, game and PT. The p95 spans were
2.008, 8.855 and 2.328. The traced motion is weaker than with the
exact placement on the earlier route. The camera and phase differed.

For a first cost check, hold the wall for 16 seconds before filming,
turn to heading −32 and pitch 10 afterwards, hold for 10 seconds and
return to the wall for 13 seconds. With one-second logs, discard the
first two and last window of each stationary hold. Median GPU time
for scenes at the light draws was 2.518 ms before filming, 2.460 ms
on the street and 2.508 ms on return. The earlier single-pose wall
hold measured 1.071 ms in five retained windows. These figures include
other scene work and diagnostic overhead. Rebuilding four BLASes every
scene is expensive even for one prefab. Test refits before expanding.

### Refitting the shared poses

`InspectMeshViews=12` keeps the placement and vertex calculations of
mode 11. It builds each region with update support and reserves the
larger of build and update scratch. Both meshes have fixed triangle
counts, vertex formats and geometry flags. Refit each BLAS in place
only after the GPU fence for a full build of this region and generation
has passed. A discarded list cannot grant permission to update. The
first frames can rebuild more than once while waiting. The scratch
barrier between poses remains necessary.

Repeat the mode 11 route at `LogSeconds=1`. Compare the two logs.

```text
python RayTracing/tools/rdc/check_wind_log.py captures/veg-verify/base/eid_12588 captures/veg-shared/ReShade.log --pose --holds
python RayTracing/tools/rdc/check_wind_log.py captures/veg-verify/base/eid_12588 captures/veg-shared-refit/ReShade.log --refit --regions 2 --holds
```

The second command also checks completed batches of four BLASes in
each region. Each full build, the first refit and every sixtieth refit
are logged. Counts can end below the final number of completed updates.
The timing report takes consecutive fixed-camera log windows outside
the recording. It removes the first two and last window from each
hold and requires at least four remaining. It checks that the last
environment readback in each retained window placed all eligible
points. The percentiles describe windows, not individual frames.

On December 30 both modes kept all eligible control points in the
retained readbacks. The two scene regions in mode 12 completed two
and three full builds respectively, then at least 2,640 refit batches
each across two generations. The route exercised both a camera turn
away from the wall and a return. All times below are medians in ms.

| View | Scene, rebuild | Scene, refit | Mean present, rebuild | Mean present, refit |
|---|---:|---:|---:|---:|
| Start | 2.369 | 0.874 | 22.68 | 21.52 |
| Wall | 2.518 | 1.053 | 24.68 | 23.05 |
| Street | 2.460 | 1.068 | 22.02 | 20.44 |
| Return | 2.508 | 1.074 | 24.69 | 23.18 |

The starting camera matched exactly with 58,032 placements. The wall
headings differed by 0.2 degrees. The street holds differed by 0.5
degrees and held 92,530 and 107,836 placements respectively. Treat
these as diagnostic runs. The 1.495 ms reduction at the start is for
the scene work of these four poses, relative to rebuilding them.

For mode 12 the wall registered at −37,0 with correlation 0.988.
Shadow p95 amplitude measured 0.738, 3.236 and 0.889 in PT, game and
repeat PT. The adjacent control measured 0.037, 0.022 and 0.041.
Refitting preserves measurable motion but leaves the shared-strength
and history limitations unresolved. Keep the experiment disabled by
default.

### Chapter 11 forest timing

The opening starts at the airfield. The forest is a short sequence
between airfield shots, including several camera cuts. Identify it by
the camera in the ambient light log, 35500 < X < 37000 and
−20000 < Y < −18000 cm. This is a repeatable timing route. It does
not give control of the camera for a gameplay traversal.

Use `compare_film.py record FOLDER pt 11 --seconds 48 --unfilmed`
with the backed-up FG-off device profile, `--ini LogSeconds=1
FrameLimit/DynamicFG=0 FrameLimit/Limit=0` and the combined lighting
build. Check mode 0 in slDLSSGSetOptions. Discard the first two and
last one-second log windows in the forest to separate the switches
between locations. Compare the placement and scene fit counts as well
as the timings. Report the switches separately.

In `veg-forest-pt1` (54d13f0891e5ef41), nine retained windows had
57,188 to 67,607 eligible control points. The last readback of each
placed all of them and the scene fit every judgement. Peak reported
usage was 12,881 MB. Median window means in ms were 33.24 per present,
21.069 on the GPU for the tracing add-on, 0.486 for scenes at light
draws and 4.767 for direct light. At (36643, −19780, 688) direct light
reached 9.810 ms with 16 lights drawn and 18 kept. The slowest present
in the retained windows took 55.2 ms. In the second entry window four
of 31 scene checks failed and the slowest present took 59.8 ms. Inspect
the transition before treating the interior figures as representative
of the whole sequence.

Run `python tools/measurements/forest_log.py captures/veg-forest-pt1 captures/veg-forest-pt2 captures/veg-forest-rt1 captures/veg-forest-rt2`
with the shared analysis Python. The four unfilmed runs each retained
nine interior windows. Times below are medians of one-second means in
ms, except for the slowest present. GPU covers the add-on's timed
passes. Scene, ambient and direct are components of that time.

| Take | Present | Slowest | GPU | Scene | Ambient | Direct | Peak usage (MB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| PT 1 | 33.24 | 55.2 | 21.069 | .486 | 14.213 | 4.767 | 12881 |
| PT 2 | 32.68 | 64.1 | 20.601 | .486 | 14.046 | 4.428 | 12941 |
| RT 1 | 32.31 | 52.1 | 19.980 | .487 | 13.458 | 4.742 | 12967 |
| RT 2 | 32.29 | 53.8 | 19.693 | .478 | 12.792 | 4.738 | 13017 |

All 1,113 interior scene judgements passed. The ambient pass took the
most time. Direct light peaked at 8.408 to 10.296 ms across runs.
Every peak had 16 lamps drawn and 18 kept.

**Entry.** Across the first two windows the four runs failed 4/73,
6/75, 5/76 and 5/75 checks. Each first failed judgement had 2,172
points within 100 m. Of these, 1,240 matched depth, 75 were nearer,
857 farther and none missed. The logged scene had 262,144 environment
instances and 145 character and prop instances. No section was waiting
for a build. The verdict recovered after 150 to 177 ms of log time.
These are delayed GPU readbacks. They do not give exact screen times.
Keep the fallback while investigating the geometry change at this cut.

**Return.** The first window back at the airfield had 0 failed checks
in all four runs, but its slowest present took 62.6 to 73.1 ms. In PT 1
the size threshold rose up to fourfold to fit the instance budget. The
last readback placed 238,618 of 347,271 eligible points. The other
three placed 246,468/361,653, 261,168/320,026 and 183,172/183,172.
Check which plants are lost before changing that budget.

**Separate film.** In `veg-forest-ptfilm` the forest starts at screen
tick 1458, during a radial blur and flying sparks. Inspect this effect
before treating a brightness change as a lighting error. The recorder
finished all 2,880 ticks. The run failed during shutdown at the known
rig exit address `exe+0xb58879` after runtime destruction. Keep the
film for diagnosis and exclude the run from timing and clean exits.

### Kalm lighting switches (2026-12-30)

Private Combined Lighting build SHA-256 prefix `d4e54f4bb67471de`, Kalm inn save,
1920 × 1080 input, 4K HDR output. Frame generation reported mode 0 throughout
the four launches. Use [the three mode sweeps](../../tools/README.md) with the same
device profile and add-on. The checker now reads the shared direct pass used in
RT with both shadows and GI, and the guide shutdown when returning to game lighting.

| Sweep | Complete windows | Frames | Successful scene checks | Packed RR evaluations between reports |
|---|---:|---:|---:|---:|
| 1 | 118 | 6250 | 5558 | 5400 |
| 2 | 119 | 6170 | 5821 | 5400 |
| 3 repeat | 119 | 6178 | 5829 | 5400 |

All 81 distinct RT combinations, both PT presets and both game controls per sweep
passed across these three runs. No failed scene judgments in those windows. This
checks which passes ran. It says nothing about the image quality of each combination.

**First attempt at part 3 failed the strict count.** The switch from rt_xqqp to PT
Performance coincided with a report to the millisecond. The following window had
51 frames with 51 GI passes, 51 reflection resolves and 51 successful scene checks.
The game drew the sun and local projection once, the combined pass replaced each
50 times, with no skipped or late passes. ApplyProfile clears g_direct_view on a
mode change. AtLightingDraw retains the game's lights until arm_next_view has
validated the new view. The counts match that one-frame handover. We left the
strict test in place and repeated all 31 steps successfully. Keep checking the
actual switch frame for a visible change.

### F2 cold start (2026-12-30)

Same Kalm settings as the mode sweeps. Four F2 presses in PT Performance, starting enabled,
returned the chosen lighting twice in about 0.01 s. With all four RT effects at Performance
and lighting disabled at launch, the first activation took 5.71 and 5.64 seconds. Both
failed the four-second target. The startup worker reported 5640 and 5568 ms respectively.
Subsequent toggles returned in about 0.01 s. The first DLSS report includes evaluations
before the first key press. Exclude that mixed report from coverage and keep timing from
the switch. The settled reports passed in both attempts.

The first evaluation can precede a usable scene. Check the first successful scene fit
after each enable as well. The two runs above reached it in 6.59 and 6.85 s. This is
a log-based upper bound on readiness. It does not measure individual displayed pixels.

A timing build spent 3457 ms of its 5601 ms startup creating the probe subsystem and
1391 ms on direct light and reflections together. Build independent compute pipelines
on the startup thread and up to three helpers per group. Join before exposing the
group and release the entire batch on failure. This changes neither shader selection
nor command submission. The probe group alone brought the worker to 3224 ms but
still missed the fit target.

| RT Performance, starting disabled | Startup worker | Renderer available | First fit |
| --- | ---: | ---: | ---: |
| Serial, first run | 5640 ms | 5.71 s | 6.59 s |
| Serial, repeat | 5568 ms | 5.64 s | 6.85 s |
| Probe group only | 3224 ms | 3.30 s | 4.51 s |
| All three groups | 2466 ms | 2.55 s | 3.40 s |
| All three groups, repeat | 2444 ms | 2.51 s | 3.73 s |

Both runs passed the four-second target. Warm reactivation reached the renderer in
0.01 s and confirmed fit in 0.17 s in each. These are new game processes on the same
PC with existing driver caches. First use after a driver update still needs a check.

Repeat the same four presses starting disabled with PT Performance and the
default shadows and AO on combined build `eb0b8bbd10eb7f7a`. Both passed, including
the settled windows with lighting off. Each row is one independent launch.

| Mode | Worker | First availability | First fit | Warm availability | Warm fit |
| --- | ---: | ---: | ---: | ---: | ---: |
| PT Performance | 2477 ms | 2.55 s | 3.65 s | 0.01 s | 0.15 s |
| Shadows and AO | 2472 ms | 2.55 s | 3.68 s | 0.01 s | 0.27 s |

One GPU validation run with just the probe change missed the crowded direct-light
test on the eye band as an occluder moved away. It got 0.936 of reference light
on the first frame (limit 0.94), then 0.991 seven frames later. The same binary
gave 0.947 on repeat. The complete change gave 0.948 and passed all 22 available
tests. Keep the threshold and investigate the run-to-run variation.

## GPU validation on 0.1.5 and 0.1.6 (2026-12-31)

From `RayTracing`, build with `./build.ps1`, then run `bash tools/run_tests.sh --gbv`
and `python tools/test_baseline.py diff`. Both previews passed all 25
required cases, including the crowded-light history test. The separate
[sunlit hair checks](../../VegetationAndHairFix/docs/layered-hair.md#sunlight-at-gameplay-distance-2026-12-31)
use the Combined build and the soft edges test.

The baseline comparison still reports three differences. The lighting profile
test ran 43,100 checks, up from 42,940, with zero errors. Both prop mask tests
now discard the command list holding a UV copy and verify that the submitted
list restages the copy. Both reported zero missed slots, down from five. Over
700 new sections per test, neither fixture ran out of slots or left a section
solid after three frames. The numbers of masks copied and returned changed.
The other 22 reports matched. The stored baseline is unchanged.

All 25 passed again on 0.1.7. The comparison report was byte-identical to
the 0.1.6 report. The separate [hair test](../../VegetationAndHairFix/docs/layered-hair.md#sharing-reads-in-the-hair-pass-2026-12-31)
also checks the very last pixel of a partial group.

### Moving cabin cuts

From `RayTracing`, on the machine with the guided replay files, use a fresh
log directory for each run.

~~~sh
python tools/rdc/replay_scene.py ../captures/guided-rt/face player --environment ../captures/guided-rt/kalm --moving-cuts 12 --cut-seed 3714 --gbv --log build/cabin-cuts
~~~

The cabin hides its surroundings. This replay supplies the distant static
scene separately. The test makes the game-view marks, settles the light and
then cuts to the same place repeatedly. Verify cells prepared on the first
frame only. Each of the first two frames must average within 5% of the
settled view, with skin, hair and bright surfaces each within 10%. Results
are in `player.txt` and the 32-pixel tile measurements in `player_cuts.bin`.
See [first light in the cabin](recon.md#first-light-in-the-moving-cabin-2026-12-31).

A repeat on 0.1.6 with seed 10317 passed with zero debug layer errors.
Hair received 98.5% and 99.1% of its settled light on frames one and two.
Skin received 97.7% and 97.1%. Bright surfaces received 98.1% and 97.0%.

Keep the Kalm test for quiet surfaces. In the cabin, even the walls move
and too few tiles meet that test's noise limit. The cabin ratios measure
brightness. They cannot rule out local flicker.

## The rail behind Rufus

Three Chapter 14 starts on January 1, 2027. The private diagnostic add-on
(`9719a1501579a6d8`, from the working lighting preview) copies a small
rectangle at the cut into the close-up. It records colour before soft edges,
the input and output of Ray Reconstruction, diffuse and specular guides and
the HDR10 picture. The first 16 presentation timestamps matched consecutive
RR evaluation numbers starting with the reset. Each set contains 68 consecutive
frames at 4K HDR, DLSS Performance, FG off. The stored pre-exposure was 0.5
throughout.

To find the shot with only shadows and AO, use the [three preceding camera
intervals](../../tools/measurements/helicopter_fg.py) and confirm a 9.6 to
9.9 second approach. For PT the light log independently locates the same
cut. Sample the fixed box x 3140–3500, y 836–934 at output resolution, and
half those coordinates for the input. Compare 0–60 ms with 800–940 ms.
The controls render at different rates. The diffuse guide averages agree
to within 0.0003 in both windows. The seam is too dark for reliable
tracking in the shadows and AO run.

| Mode | Colour before soft edges | RR input | RR output | Display nits |
| --- | ---: | ---: | ---: | ---: |
| PT Performance | −29.0% | −31.8% | −30.2% | 1.134 → 0.541 |
| PT, moving diffuse disabled (`pt_debug=2`) | −25.4% | −25.7% | −24.2% | 0.073 → 0.043 |
| Shadows and AO | −21.8% | −22.2% | −21.9% | 0.025 → 0.015 |

The light falls before reconstruction. The decline in PT input was
0.01926 → 0.01314. Removing the diffuse term left 0.00517 → 0.00384.
About 78% of the absolute drop disappears along with most of the light
on the rail. The other terms still darken. The camera moves in this shot,
so these readings alone cannot separate moving illumination from a change
in the cache. Keep the [approach test](recon.md#opaque-cabin-surfaces)
separate from this close-up.

### The rail with the camera held still

Use the same 68-frame readback. First reduce the minimum world step
during the approach, then hold the clock at the observed close-up cut.
Simply calling freeze on the cut was too late. That first trial still
moved 41.1 cm over the measured interval. Discard it for this test.

From 200 to 940 ms after reset the recorded view and projection
matrices were constant in the following three runs. Jitter was still
enabled. Use the same fixed patch and compare 200–300 ms with
800–940 ms. The seam moved at most one display pixel within each
take. Its absolute location varied between takes.

| Mode | Before soft edges | RR input | Display luminance |
| --- | ---: | ---: | ---: |
| PT | −16.72% | −23.53% | −40.34% |
| Full RT | −12.72% | −23.67% | −42.02% |
| PT with direct evaluation of moving hits (`bounce_test=1024`) | −21.69% | −28.03% | −38.91% |

Pre-exposure stayed at 0.5. The mean diffuse and specular guides
changed by at most 0.02% in the patch. In each take the two source
lamps recorded by LampLog had constant positions, radius, colour,
direction and cone across the interval. The eye log showed an 8×
lift. The uncached [moving hit reference](../src/indirect/moving_cells.hlsli)
took 2.12 seconds for 68 frames versus 1.21 in normal PT. Compare
equal times. The decline persists without camera movement and without
that cache. Other lighting histories and the intervening game passes
remain possible contributors. An exposure override for the finished
picture would hide the change without identifying it.

### Helicopter motion with the lining check

Two 38-second 4K 60 Hz, gain 3 films with the extracted 0.1.0-rc.5
build, HDR, DLSS Performance, FG off. [Moving grain](../../tools/measurements/moving_grain.py)
uses the recorded screen ticks around the close-up cut. The 95th
percentile must be at most one video luma level in each box.

| Mode | Ceiling | Wall | Beam | Tracked rail from tick 0 to 55 |
| --- | ---: | ---: | ---: | ---: |
| PT Performance | 0.51 | 0.49 | 0.60 | 40.88 → 29.49 |
| Full RT Performance | 0.49 | 0.49 | 0.66 | 43.19 → 30.97 |

The three grain checks passed in both modes. The full uninterrupted
guide check failed in both. The log lost the current soft-edge copy
for 361 ms in PT and 360 ms in RT, ending about 7.8 s before the
close-up. The earlier PT build recorded 362 ms in the same place.
The film shows the helicopter tail moving across dark sky as the
chapter title appears. There was no obvious full-frame flash there.
The guide returned before the measured panels entered view.

Two additional unfilmed flights on a diagnostic copy of rc.5
(`25ad61f72f5f`) resolve this particular interruption. Record
`g_presents`, `g_layers_drawn`, `g_layer_draws`, `g_composites`,
the requested format and snapshot result at `GetSnapshot`. Count
the fog passes that reach the 12-present inactivity test in
`CheckFog` and those that return there. Check every evaluation
between the last success and the next one.

| Run | Last draw before inactivity | Last guide | Missing | Next draw and guide | Draw counter during gap | Blend counter during gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| PT | 7945 | 7957 | 36 | 7994 | 23853 | 3814 |
| RT | 7655 | 7667 | 36 | 7704 | 23665 | 3784 |

In each run all 36 fog passes took the idle return. Neither the draw
nor blend count advanced. The input format stayed at 10. On the next
draw the blend count rose by one and RR obtained a current snapshot
in that same present. No soft-edge layer waited for a blend during
this gap. Preserve the idle path and the check for unexpected missing
guides elsewhere. The rail still dims with the guide present.

### Rendered and displayed rates with frame generation

Local candidate rc.5, RTX 5070 Ti, 4K HDR, 240 Hz, PT Performance
and DLSS Performance. The installed profile requested 2×. Compare
the game setting with Adaptive at 25% and the same 237 FPS display
limit. Pan back and forth from the Gongaga jungle and Cosmo village
saves without recording video. Use one 92-second PresentMon trace
per run with `--qpc_time --no_track_input --no_track_gpu` and a
16,384 entry presentation buffer. For each trace
[`frame_delivery.py`](../../tools/measurements/frame_delivery.py)
counts frames reported by the renderer and screen changes timed
by PresentMon, aligned to the same whole counter intervals
(84.3–85.3 s). A queued frame can cross either end.

| Place | Setting | Rendered FPS | Displayed FPS | 99th percentile display interval | Longest |
| --- | --- | ---: | ---: | ---: | ---: |
| Jungle | Game 2× | 34.77 | 69.53 | 18.64 ms | 23.47 ms |
| Jungle | Adaptive | 30.40 | 182.41 | 7.56 ms | 17.42 ms |
| Village | Game 2× | 39.46 | 78.91 | 15.12 ms | 21.72 ms |
| Village | Adaptive | 32.99 | 197.93 | 6.42 ms | 11.85 ms |

Adaptive stayed at 6× in all 327 jungle and 322 village samples
inside the trimmed traces. Neither had a new options call there.
Rendering slowed by about 13% and 16% respectively. Keep the game
setting as default. These steady pans do not test switching in combat,
input lag or visible tearing. Tearing was allowed on independent flips.

PresentMon reported 17,955–50,622 lost ETW events. In these four
traces the number of changes agreed with the render count times
the observed multiplier within one frame, and the longest interval
between submissions was under 38 ms. Retain that limitation for
the tails. Discard two earlier Adaptive runs with GPU tracking.
They lost entire intervals of events, including 2.28 s in the jungle
and 8.44 s in the village. Renderer reports continued inside those
holes. Summing display intervals alone would miss the loss because
the first event after the hole spans it.

## Private flight comparison (2026-12-31)

The extracted 0.1.7 add-on ran 25 unfilmed Chapter 12 flights on the
RTX 5070 Ti at 4K HDR, DLSS Performance, frame generation off. Compare
each with its counterpart on 0.1.5 using the same settings file, graphics
profile and save. Each row averages the individual runs over seconds
3 to 146. The last column counts gaps between presents across all the
matched runs in the row. Quality refers to the lighting preset.

| Lighting | Runs | FPS | Slowest 1% FPS, earlier → now | Gaps over 50 ms, earlier → now |
| --- | ---: | ---: | ---: | ---: |
| Limiter alone | 3 | 163.57 | 93.01 → 92.85 | 0 → 0 |
| Off, game's SR hints | 3 | 144.36 | 79.99 → 81.52 | 0 → 0 |
| Off, Auto SR | 2 | 118.35 | 68.10 → 69.68 | 0 → 0 |
| Shadows and AO Performance | 3 | 69.30 | 35.12 → 35.87 | 1 → 0 |
| Shadows and AO Quality | 3 | 63.96 | 29.51 → 30.72 | 7 → 4 |
| Full RT Performance | 2 | 50.55 | 21.77 → 25.11 | 30 → 15 |
| Full RT Quality | 3 | 42.27 | 15.33 → 20.10 | 86 → 56 |
| PT Performance | 3 | 50.06 | 21.45 → 25.02 | 43 → 19 |
| PT Quality | 3 | 41.30 | 15.64 → 20.07 | 77 → 53 |

PT Performance averaged 49.70 FPS previously. On the second pass only,
both full RT and PT had a long gap near 96 seconds. PresentMon showed
200 and 224 ms of GPU activity respectively two presents before gaps of
201 and 225 ms. The video memory samples in both log windows were more
than 1,400 MiB under budget. Only the PT window showed a corresponding
jump in the indirect lighting timer. The cause remains open.

Two profiles lack a third repeat. The working builds share a revision
label and were identified by archive and add-on hashes. Keep the published
table separate until a clean build completes the full schedule.

## Live Gongaga wind on nearby foliage

`FoliageWind=1` under `[FF7RebirthRayTracing]` opts into a restart-only experiment.
Use the two [0.0.9 prepasses](#gongaga-grass-detail-and-wind-in-009).
Only group `4f0fe1a4038b8541` and the full cuts of prefabs 7, 12 and 13
qualify. The 7,017 instances of prefab 5 still use the grass detail
selector. These captures show no wind on those blades.

At replay of base shader `02fee41a3fe1dd139a7688e274a1609b` the GPU
finds the drawn group by its control points. It checks dimensions,
weight indices and two checksums per clip before publishing the keys,
pivots and packed weights into the mod's own buffer. A completed
survey makes a clip available. The generation's decode verifies its
own triangle count, deformation range and index checksum per mesh.
Missing detail, an unrecognised clip, a missing view or a missing
mesh record leaves the affected plants at rest.

The lighting view selects up to two, one and three wind strengths for
those prefabs respectively, rounded to sixteenths. Selection is by
projected bounding sphere and the game's distance fade. Unrepresented
strengths and offscreen plants retain static geometry. The GPU interpolates
the four transforms from the live clock and applies the measured weights
around their local pivots. Each scene region owns six single-mesh BLASes
for up to 18,692 triangles in total. The first completed build per region
and topology permits subsequent in-place refits. The original triangle
positions, UVs, mask and albedo records remain available as a fallback.

Build `foliage_pose_test` and run from the repository root. Use the
full-detail cut JSON from `export_cut_reference.py` at the approach.
The test reads the original mesh streams locally in a temporary directory.

```
python RayTracing/tools/rdc/test_foliage_pose.py captures/gongaga-31/entry/eid_4342 private/livewind31/cut.json RayTracing/build/foliage_pose_test.exe
python RayTracing/tools/rdc/test_foliage_pose.py captures/gongaga-31/post/eid_4260 private/livewind31/cut.json RayTracing/build/foliage_pose_test.exe
```

At the captured clock and 317 ms later the production shaders agreed
with the CPU reference. The placement records, copied UVs, material
records and original geometry matched exactly. The peak below measures
the change between these two poses, in local model space.

| View | Nonzero strengths in sixteenths | Placements | Max coordinate error | Peak motion |
| --- | --- | ---: | ---: | ---: |
| Gate | 12 at 14, 13 at 3, 2, 1 | 9 | 0.000062 cm | 6.57 cm |
| Approach | 7 at 3, 2 | 2 | 0.000004 cm | 0.124 cm |

In `nr31-wlive` PT verified all three clips and mesh mappings. The
live selections at the gate and approach matched replay. The 41 route
checks found 93.51% depth agreement on 429,605 tagged vegetation rays.
Those rays mainly test the grass and its opacity. In a separate diagnostic
build (`nr31-walt`), alternating five-second blocks of wind off and on
gave 97.29% and 97.32% agreement across the whole view facing the
plants at heading 75°, with nine depth checks per state. At the approach
the values were 95.10% and 95.07%. Neither comparison establishes
improved shadow quality. Camera jitter, animation and unrelated geometry
also affect the results. The timing switch is absent from regular builds.

### Traced hits and timing

The first 0.0.10 candidate with `CheckVegetation=1`, `FoliageWind=1`
and the lighting preview's usual grass settings reports committed hits
on the six live slots. Check bits 21–23 of the fourth word of each
sample identify the camera hit and bits 24–26 the sun blocker. Zero
means the ray did not commit a hit on a live pose. A sun probe starts on the visible surface. These are counts
on the diagnostic grid, including repeated samples of a stationary view.

| Film and view | Checks | Camera on wind | Within 1% of game depth | Sun blocked by wind |
| --- | ---: | ---: | ---: | ---: |
| PT `wready` gate, checks 61–69 | 9 | 7,577 | 7,366 | 4,918 |
| PT broad leaves, 86–94 | 9 | 4,961 | 4,716 | 4,724 |
| PT approach, 144–152 | 9 | 355 | 332 | 7 |
| PT after backing up, 169–177 | 9 | 7,263 | 6,868 | 3,819 |
| PT whole run, including the above | 179 | 80,953 | 77,824 | 53,442 |
| RT `wrt` gate, checks 61–69 | 9 | 7,579 | 7,359 | 4,944 |
| RT approach, 170–178 | 9 | 132 | 122 | 6 |
| Revised PT `wlayer` gate, 58–66 | 9 | 7,597 | 7,384 | 4,934 |
| Revised PT approach, 114–122 | 9 | 616 | 581 | 37 |
| Revised PT whole run | 124 | 50,358 | 48,732 | 31,237 |
| Final PT `w15wind` gate, 62–70 | 9 | 7,614 | 7,382 | 4,874 |
| Final PT broad leaves, 87–94 | 8 | 4,420 | 4,193 | 4,194 |
| Final PT approach, 146–153 | 8 | 0 | 0 | 0 |
| Final PT after backing up, 170–178 | 9 | 7,014 | 6,636 | 3,636 |
| Final PT whole run | 181 | 78,737 | 75,749 | 53,155 |

All six slots received both kinds of hit in `wready`. Four did in
`w15wind`. At the approach the final run still selected the two
strengths for prefab 7 but none of these grid samples hit it. The
route totals show that the moving geometry enters the queries.
They do not measure the change in shadow error against stationary
geometry.

For timing, hold the camera at (10672, 247997, 3545), yaw 73.6°,
pitch -10°. Use PT Performance, RR, 1920 × 1080 to 4K with fixed
2× generation, no films and no depth checks. The diagnostic build
switched every five seconds. Keep seconds 1.0 to 4.6 inside each of
13 complete blocks. PresentMon recorded 985 rendered intervals with
wind off and 834 on. Camera drift was zero.

| Wind | Mean ms per rendered frame | Weighted mean of block p95s, ms | GPU busy per rendered pair, ms |
| --- | ---: | ---: | ---: |
| Off | 25.378 | 26.296 | 25.334 |
| On | 25.738 | 26.757 | 25.687 |

The six adjacent off/on pairs added 0.394, 0.504, 0.322, 0.391, 0.443
and 0.527 ms per rendered frame, median +0.419 ms. The last off block
only contributes to the pooled values. This measures one camera and
includes the whole change. Keep wind opt-in pending wider moving
shadow and silhouette comparisons.

## Stationary clothing blackout in Gongaga

The jungle save starts on the path. Aim to 35°, tilt to -10°, walk
forward for four seconds and release. Stop near (12140, 249666, 3708).
Aerith stands on the right. Start filming immediately after releasing
the key. A later film of the same camera can miss the entire problem.
Frame generation and the wind experiment are independent variables.

```
gate wait=12 face=35 tilt=-10 wait=5
ready face=35 wait=3
walk hold=w,4 film=still:1880:1:scale=6,x0=1560,y0=492,x1=3552,y1=2100
```

Use the steps with `tools/drive.py open`, the jungle save, PT Performance,
4K HDR and 2× FG. For 1× set `FrameLimit/DynamicFG=2` and
`FrameLimit/GeneratedFrameWeight=0` for the session and record at least
26 seconds. Read each film with the command below, substituting its folder.

```
python RayTracing/tools/gongaga_flash.py captures/nr31-wfix
```

The reader uses median HDR10 colours to isolate the interiors of the
pale dress and red jacket and decodes PQ before computing luminance.
Check the reported boxes against a still. A flagged frame has over a
quarter of an interior below a quarter of its own per-pixel median
luminance in seconds 7–26. Each uninterrupted run counts as one event.
These are two measurements of the same character and can overlap.

| Run (PT unless stated) | Shown per rendered | Frames in window | Dress events / frames | Jacket events / frames | Lowest dress / jacket median, nits |
| --- | ---: | ---: | ---: | ---: | ---: |
| 0.0.9, `wparty` | 2 | 1,210 | 8 / 14 | 2 / 6 | 24.77 / 0.07 |
| Before correction, `wone` | 1 | 648 | 2 / 2 | 2 / 2 | 26.84 / 0.10 |
| First offset trial, `wfix` | 2 | 1,170 | 0 / 0 | 0 / 0 | 124.17 / 3.90 |
| First offset trial, `wfix1` | 1 | 647 | 0 / 0 | 0 / 0 | 128.22 / 4.04 |
| First candidate, `wready` | 2 | 1,156 | 0 / 0 | 0 / 0 | 129.93 / 3.75 |
| First candidate RT, `wrt` | 1 | 670 | 0 / 0 | 0 / 0 | 127.74 / 4.12 |
| Solid surfaces only, `wsolid` | 2 | 1,160 | 6 / 11 | 0 / 0 | 0.04 / 3.87 |
| Character bias, `wlayer` | 2 | 1,206 | 0 / 0 | 0 / 0 | 125.73 / 3.83 |
| Character bias, `wplain` | 1 | 649 | 0 / 0 | 1 / 2 | 118.28 / 2.39 |
| One depth step, `wexact` | 1 | 661 | 0 / 0 | 0 / 0 | 130.09 / 3.79 |
| New view key with logging, `wkey` | 2 | 1,208 | 0 / 0 | 0 / 0 | 124.81 / 3.47 |
| 0.0.10 with wind, `w15wind` | 2 | 1,166 | 0 / 0 | 0 / 0 | 122.04 / 3.66 |
| 0.0.10, `w15normal` | 1 | 654 | 0 / 0 | 0 / 0 | 129.21 / 3.93 |
| 0.0.11, `sp3` | 1 | 655 | 0 / 0 | 0 / 0 | 128.02 / 3.87 |

All run names have the local prefix `captures/nr31-`. The first film
sampled every eighth pixel at scale 8. The others used scale 6.
The typical dress median was around 130 nits. These tests cover
the same arrival and animation window on repeated visits. `wkey`
stopped about 36 cm short. The masks for the labelled runs still
cover the character. The omitted `wleaf` mask did not.

### Isolating the lighting error

* `walt/near` caught blackouts with wind both off and on. The private
  0.0.9 control predates the implementation of live wind.
* In `wsplit` a diagnostic showed the input and output of Ray
  Reconstruction side by side. All five affected frames already had a
  dark patch at input. At frame 373 the median green channel in the
  sampled dress interior fell from about 114 to 25 nits before
  reconstruction and from about 126 to 24 nits after it.
* `wbands` changed adjacent eight-pixel strips at render resolution in
  `PathIndirectChar`. At frame 402 median green was 62 nits on the
  normal path, 128 with static geometry alone and 52 with moving
  geometry still visible within one metre. Shortening the moving-wall
  search left the problem.
* `wdepth` compared the original launch point with offsets along the
  camera ray and along the local geometric normal. A fourth strip
  encoded how far the traced skinned triangle stood ahead of the raster
  surface. The difference crossed several centimetres during the
  flashes. Frame 416 measured 8.9, 122.8 and 125.2 nits respectively.
  The diagnostic variants are local only.

Early attempts moved the indirect ray origin on pixels with a skinned
hit in front of the visible depth. `wfix`, `wfix1`, `wready` and
`wrt` used that approach. It let light through a separate strand card
in the offline `seen_player` check. Limiting it to solid material in
`wsolid` restored the shadow but left the skirt black. A second query
for an underlying receiver still let intermittent blackouts through.
With a narrow depth test, `wleaf` frames 772 and 840 showed a dark
jacket. Aerith stepped left during the latter run, so its fixed dress
mask also covered background. Do not count those mask changes as
blackouts. None of these shader trials is in the final build.

### Why two poses entered the same scene

* In `wpeel`, check 195 at capture frame 5267, record the nearest
  dynamic intersection along the camera ray and any dynamic surface
  within 10/255 cm of raster depth. The grid samples every fifth
  render pixel. Among 463 skinned hits more than 0.4 cm in front in
  the party box, 442 had a second hit at raster depth. Only 12 of those
  shared the same instance. Slots 85 and 193 overlapped on matching
  sections 0, 2 and 5. That check saw 231 dynamic instances, with 66
  and 54 in the neighbouring checks. This arrival stopped a few metres
  short of the usual camera. Use it for the overlap evidence only.
* In `wact`, log the recording and submission frames of the blocks
  chosen in `FillScene`. At present 5220, the 322 instances included
  75 from six presents ago, 75 from four ago, 55 from two ago and
  117 current. Those poses can block a character's own light. The
  blocks belong in the ring for lists still in flight. The problem
  was which blocks had the same view identifier.
* `capture::ViewKey` used to combine the state frame index and the
  bit pattern of the camera translation's X component by XOR before
  mixing either. Even a stationary camera moves by a few float steps.
  With Y and Z unchanged, a matching change in X cancelled the frame
  difference exactly. The scene selected earlier blocks as well as
  current ones.

The revised identifier starts with the index and X in separate halves
of the word and preserves the frame's low byte independently of the
translation. Nearby state frames can no longer alias in the eight-present
draw history. Repeated draws of a view keep one key. The same test in
`fit_seen_test` covers a stationary view, low-bit cancellation, changes
of viewpoint within a frame and counter wrap. The fix changes scene
selection for all effects. It adds no ray queries or lighting bias.

In `wkey` log the three translation words and frame index at each
distinct gameplay view during the film. Replay both calculations
on these same inputs. For example, frame 5598 had translation words
`c63d433d c873cc53 c567d003` and 5599 changed only X to `c63d433c`.
Both the X word and the index changed by the low bit. The original
calculation gave the same key. This pair is in `fit_seen_test`.

In 942 state frames, 55 pairs one to seven frames apart (47 distinct
later frames) had equal keys under the old calculation. The new one
produced 942 unique keys. The live scene reported no gathered block
from an earlier present. The temporary logging is absent from the ZIP.
This check measures the conditions that can cause a flash, not the
number of visible flashes.

### Ground specks at the gate

In `wfix1/dirt`, stationary 1× PT, record before the walk with
`film=dirt:580:4:x0=1088,y0=896,x1=1616,y1=1344`. Compare each green
channel in linear light with the dimmer of two frames before and two
frames after, requiring both neighbours to exceed 3 nits. Eight
samples across two frames lost more than 75% of their light.
Frame 196 at output (1603, 1112) went from 32.4 to 7.1 to 32.0 nits.
The darkening also covers adjacent pixels. Track this separately from
the clothing correction.

In the first candidate run `wrt`, keep the same camera at the gate and use
a 512 × 400 crop from (1136, 896). Allow 25, 70, 85 and 70 settling
frames respectively. Compare the same coordinates in the two
neighbours at ±2 frames. Exclude the first and last two frames.
Each hit counts a sample with linear green below 25% of the lower
reference. The test adds 0.01 nit to both values before division.

| Step | Recorded frames | Samples | Frames with dips | Lowest ratio |
| --- | ---: | ---: | ---: | ---: |
| RT | 700 | 57 | 3 | 11.0% |
| PT | 700 | 0 | 0 | 45.1% |
| Lighting off | 1,000 | 0 | 0 | 55.3% |
| Return to RT | 500 | 18 | 2 | 23.2% |

Frame 282 in the RT step at (1321, 1043) measured 44.9, 4.6 and
43.1 nits on three consecutive presents. No pixel tripped the
threshold twice within a step. This confirms a transient drop in
several small patches. The exposure times differ, the tests are
short and earlier PT runs include dips. To repeat, use the following
command with steps `ray`, `path`, `original` and `returnrt` in turn.

```
python RayTracing/tools/gongaga_flash.py captures/nr31-wrt --ground --step ray
```

### Comparing the ground before reconstruction

The private `wspeck` run at the gate shows the same 512 × 400 patch
four times beside itself. Guide 7 leaves the output patch alone. To
its right it shows the input to RR, the colour before transparency
and the diffuse albedo on the same frame. Record one pixel in two in
each dimension at 4K with FG off, RT Performance and experimental
wind on. As above, exclude two frames at each end of every step.
The counts below use the displayed output patch.

| RT switches | Frames scored | Frames below 25% | Frames below 50% |
| --- | ---: | ---: | ---: |
| GI and reflections | 916 | 5 | 14 |
| GI, reflections off | 816 | 1 | 5 |
| Reflections, GI off | 816 | 0 | 0 |
| Both back on | 716 | 6 | 18 |

At frame 272 after restoring both switches, the darkest output sample
was down to 5%. Take its connected component of 59 samples below 70%.
For each panel, divide its mean green over that area by the median of
the four means at ±1 and ±2 frames. The output was 26% of usual,
the RR input 6%, the colour before transparency 6% and albedo 102%.
The corresponding values at frame 305 of the first step were 32%,
3%, 5% and 92% over 23 samples. Small differences in alignment can
come from jitter and reconstruction. These events already have a dark
cluster in the noisy lighting input. Individual input samples are
expected to vary. Turning off GI also changes the mean lighting
and the choice of pass. This does not isolate a particular shader
instruction or prove the cause of every speck.

### Quality options at the gate

In `wexact`, use the same full-resolution crop with wind off, FG off
and a fixed viewpoint. This trial used the narrow receiver check. Allow 70
presents before the first step and 90 between steps. Use `quality_mask=0` for each
Performance step, 32 for path tracing Quality and 8 for RT with
Global illumination Quality. Enable GI and reflections together in RT.
Change the step name as needed for the other four films.

```
python RayTracing/tools/gongaga_flash.py captures/nr31-wexact --ground --step ptperf
```

| Step | Frames scored | Samples below 25% | Frames with dips | Lowest ratio |
| --- | ---: | ---: | ---: | ---: |
| PT Performance `ptperf` | 636 | 30 | 1 | 10.47% |
| PT Quality `ptquality` | 646 | 0 | 0 | 60.73% |
| RT Performance `rtperf` | 696 | 333 | 11 | 4.05% |
| RT GI Quality `rtquality` | 696 | 1 | 1 | 24.72% |
| RT Performance `rtback` | 616 | 43 | 3 | 5.16% |

One RT Performance sample at (1488, 1091) went from 32.73 to 1.29
and back to 32.38 nits in consecutive frames. The two Performance
steps differ substantially in counts. Quality helped in this test,
with a residual dip in RT. Both Quality settings change sampling and
can cost frame time. The short runs do not establish a rate across
scenes or a fix. Keep the default settings and track this separately
from the arrival after the walk.

Repeat the same five steps in 0.0.10 with `nr31-w15normal`, the
revised view key and the original lighting shaders.

| Step | Frames scored | Samples below 25% | Frames with dips | Lowest ratio |
| --- | ---: | ---: | ---: | ---: |
| PT Performance `ptperf` | 636 | 0 | 0 | 30.87% |
| PT Quality `ptquality` | 646 | 0 | 0 | 51.40% |
| RT Performance `rtperf` | 696 | 471 | 7 | 5.72% |
| RT GI Quality `rtquality` | 696 | 0 | 0 | 35.57% |
| RT Performance `rtback` | 616 | 107 | 3 | 6.21% |

At (1215, 1295), RT Performance frame 622 measured 1.76 nits
between 31.35 and 30.68. The view correction left these ground
dips reproducible. Both RT Performance steps had severe dips and
the intervening RT GI Quality step had none in this run. The earlier
Quality step had one. In PT, the deepest dip stayed above the
threshold in both steps this time.

### Isolating the ground dips

Use the same stationary gate crop and threshold as above. In the
0.0.10 control `nr31-spbase`, use RT Performance with GI and
reflections enabled, no frame generation and wind off. Switch only
`pairs`. Give each step 70 settling frames and record 1,060 consecutive
frames. Score the middle 1,056 frames of each step.

| Step | Rays | Frames below 25% | Frames below 50% | Samples below 25% |
| --- | --- | ---: | ---: | ---: |
| `paired` | Shared | 14 | 31 | 902 |
| `single` | Individual | 1 | 6 | 23 |
| `again` | Shared | 7 | 17 | 281 |
| `last` | Individual | 1 | 2 | 51 |

Inspect the earlier `wspeck` frames with the four panels. For
`both` and `again`, centre a 5 × 5 render-pixel box on each output
sample that dropped below 25%. The median box contained 23 green
readings below 5 nits at the input to Ray Reconstruction. Boxes can
overlap. The dimming starts in clusters of noisy samples.

#### Following the rays

In a temporary build (`nr31-sp1`) reserve two words per pixel at
the end of the work lists for the 256 × 200 render patch starting at
(568, 448). Write diffuse green, first hit distance, direction, surface
category, pair role and two frame bits. Read back the words alongside
the corresponding 512 × 400 output crop. The frame bits advanced
without gaps across all five steps. The game reported the known
shutdown fault after finishing all 5,250 frames of this diagnostic run.
The recording code and test switches are absent from the preview.

For each affected frame, take the most severe dip and its connected
component below 70% of the reference, with four-way connectivity.
Map that region to the half-resolution render grid and count each
pixel once. Compare the same coordinates at ±1 and ±2 frames.
These counts include both pixels when they share a ray.

| 0.0.10 pairing | Render samples | Sky, dip / nearby | Masked scenery, dip / nearby | Masked within 1 m, dip / nearby |
| --- | ---: | ---: | ---: | ---: |
| `control`, 12 affected frames | 766 | 8.2% / 33.9% | 65.0% / 43.6% | 40.6% / 27.2% |
| `back`, 8 affected frames | 282 | 6.7% / 39.6% | 54.6% / 33.5% | 19.9% / 11.0% |

Masked scenery includes foliage. A hit alone does not identify a plant.
The crop as a whole had about 25% masked hits and 42% sky. With
the usual 3 × 3 tiles, all nine offsets in a tile chose the same
partner tile and the same side to trace from. Pixels still drew
different directions, but an entire tile could sample the shade at
its neighbour's location. Enlarging the tiles to 6 × 6 raised the
affected frame count to 81 of 1,046. At the worst patches in that
step, 69.6% of samples borrowed the other pixel's ray, compared with
42.8% in the neighbouring frames. Spreading the directions over nine
strata alone gave 5 affected frames at the original spacing and 76
with wider spacing, also out of 1,046 each.

#### Keeping the ray budget

Choose partners independently for the nine offsets inside a tile.
Both endpoints keep their offset, which still partitions the view into
pairs. Also split the two random coordinates used to sample direction
into nine equal cells. Pixel (x, y) visits cell (x + y, x + 2y)
modulo three, shifted randomly each frame. These are coordinates
in the sampling square, before choosing the final world direction.
The determinant is one, so a full 3 × 3 tile visits every cell once.
Keep the usual within-cell jitter and lobe weights. Different materials,
surface normals and the reflection of rays below the surface all
affect the resulting directions.

Share the random shift within a 12 × 12 pairing block. Both ends
of a shared ray then use the same cell. With one ray per pixel,
rotate every 3 × 3 tile independently. Multi-ray diffuse sampling,
lighting weights and the alpha test are unchanged. The GPU check in
`fit_seen_test` calls the production shader functions over 256 frames,
checking coverage, distance, which end traces and the distribution
of partners and cells.

The first comparison (`nr31-sp2`) ran out of writer time in its
third step. Exclude that recording. Repeat at the gate in
`nr31-sp2b` with every second pixel in each direction, still sampling
every frame. All steps use RT Performance, 60 settling frames each.

| Direction and pairing | Frames scored | Frames below 25% | Frames below 50% | Mean green, nits |
| --- | ---: | ---: | ---: | ---: |
| Original `control` | 786 | 4 | 10 | 26.516 |
| Separate partners, shift per block `latin` | 1,176 | 0 | 1 | 26.521 |
| Separate partners, shift per tile `local` | 1,176 | 4 | 10 | 26.567 |
| One ray per pixel, shift per tile `unique` | 1,176 | 1 | 2 | 26.563 |
| Separate partners, original directions `ind` | 1,176 | 2 | 10 | 26.600 |

The 0.0.11 preview used the block shift with shared rays and the tile
shift for single rays. When a particular pair could not share, both
directions retained the block shift. The [Kalm noise test](#sampling-noise-in-kalm)
later retired this sampling pattern in play. Mean green is
the average of the scored frames across the crop, in linear light.
These short runs compare settings at one camera.

#### Cost at the gate

Use the same camera as the films. PresentMon recorded steady RT
Performance intervals with 1920 × 1080 to 4K Ray Reconstruction
and fixed 2× frame generation. A timing build alternated the 0.0.10
and revised paired shaders every five seconds. No frame recording
or depth checks. Use seconds 1.0 through 4.6 in each complete block
and differences in adjacent block pairs. The view origin was (0, 0)
in the render texture. The final shader also handles offset view
rectangles by indexing the cells relative to the view.

| Shader | Rendered intervals | Mean ms | Weighted mean block p95, ms | GPU busy per rendered pair, ms |
| --- | ---: | ---: | ---: | ---: |
| Original | 963 | 26.043 | 27.481 | 25.894 |
| Revised | 823 | 26.123 | 27.587 | 25.970 |

The six paired differences were +0.072, +0.002, −0.071, +0.122,
+0.182 and +0.125 ms. Median +0.097 ms per rendered frame. The
last original block contributes only to the pooled values. This
is one measurement at a stationary camera. The timing switch and
the older shader are absent from the preview.

#### Full-resolution check in 0.0.11

Repeat the exact `w15normal` film at the gate as `nr31-sp3`. The
five steps use the same 512 × 400 crop, number of settling frames,
switches and camera. Frame generation and live wind are both off.
The counts below use scored frames. The 50% column includes the
more severe readings in the 25% column.

| Step | Scored | Below 25%, 0.0.10 → 0.0.11 | Below 50%, 0.0.10 → 0.0.11 | Lowest ratio, 0.0.11 |
| --- | ---: | ---: | ---: | ---: |
| PT Performance | 636 | 0 → 0 | 2 → 2 | 45.22% |
| PT Quality | 646 | 0 → 0 | 0 → 2 | 34.96% |
| RT Performance | 696 | 7 → 0 | 19 → 1 | 45.44% |
| RT GI Quality | 696 | 0 → 0 | 2 → 3 | 39.70% |
| RT Performance again | 616 | 3 → 1 | 13 → 3 | 12.88% |

Across the two RT Performance samples, severe dips went from 10
to 1 of 1,312 frames and from 578 to 42 individual pixel samples.
Mean linear green across those scored frames was 26.617 nits before
and 26.534 after (−0.31%).
Frame 125 of `rtback` still shows a dark patch on the path. At output
(1283, 1189), three successive green readings were 29.07, 3.74 and
29.07 nits. Smaller drops remain in all five steps. The two short
Quality recordings had slightly more of them on this visit. The
change targets the single-ray cases. The measurements do not establish
a benefit in Quality or a general rate of flicker in other locations.

To repeat the analysis, run the following command on each recording.
The reader also reports mean green, the scale and the number of frames
that fell below half of the reference. The frame indices start at zero.

```
python RayTracing/tools/gongaga_flash.py captures/nr31-sp3 --ground --step rtback
```

The full-resolution run continued with the same four-second walk.
The 655 scored frames after the walk had no dress or jacket events.
The lowest medians were 128.02 and 3.87 nits respectively.

#### Repeat with live wind and 2× frame generation

In `nr31-sp3fg` enable `FoliageWind=1` and fixed 2× frame generation.
Keep the same area. Record every present and sample every second
pixel on each axis (`scale=2`). Use Performance with 145 settling
frames in each step. The comparison at ±2 displayed frames now spans
one rendered interval on each side. This is a separate check. The
different spacing and frame generation rule out pooling it with the
full-resolution 1× results.

| Step | Scored | Below 25%, frames | Below 50%, frames | Lowest ratio | Mean green, nits |
| --- | ---: | ---: | ---: | ---: | ---: |
| RT Performance | 2,396 | 1 | 4 | 24.99% | 26.475 |
| PT Performance | 2,076 | 2 | 2 | 7.68% | 26.523 |

In PT, frame 1720 at (1380, 1152) still fell to 2.64 nits. The RT
case just crossed the threshold, with one sample in frame 1715.

The four-second walk after these steps gave 1,160 scored PT frames.
The jacket test flagged none. Aerith moved sideways. The fixed
dress mask included background for part of this film and flagged
55 frames in four runs. Check frames 916, 998, 1080, 1092 and
1175. All show a lit dress. Keep this film out of the full-dress
event table. For a secondary check, use the interior of the skirt
from (2610, 1416) up to (2688, 1530) in output coordinates. Apply
the same per-pixel and frame thresholds in the original time window.
This area flagged 11 frames of `wparty` and 7 of `wsolid`. It flagged
none of `w15wind`, `sp3` or `sp3fg`. Its lowest median in the latter
was 104.82 nits in frame 1091.

## Moving vegetation in 0.0.12

### Grasslands in motion

Load the meadow, let streaming settle, turn to −141°, tilt down 10°,
then turn to −110° and tilt down 19°. Return to −141°, walk forward
for four seconds and wait 12 seconds. PT Performance with RR, 1080p
to 4K, frame generation off. Keep the character settings fixed. At
(137296, −48538, 7642), yaw −141.1°, pitch −19.4°, record the HDR10
rectangle (2160, 810) to (3120, 1650) every second rendered frame.
Leave time running. For each change reload the scenery pipelines and
let them settle for at least 13 seconds. Check the initial setting
again after the other two.

Each take in `nr31-vmead` has 132 pictures spanning 7.1–7.6 seconds.
Take the grid points that tested a native grass texture on at least
half the depth checks during the first take and the five seconds
before it. Keep those same 8,806 screen positions throughout, including
the points that later show ground. At each position encode luminance
as PQ on a 0–255 scale. Discard the six lowest and six highest readings,
then take the range. Motion, lighting variation and reconstruction noise
can all contribute. The last column measures the mean magnitude of a
3 × 3 Sobel gradient divided by eight on the individual frames.

| Scenery threshold / dither | Median range | 95th percentile | Range over 5 | Mean gradient |
| --- | ---: | ---: | ---: | ---: |
| 0.40 / 0 | 2.01 | 5.12 | 5.35% | 8.49 |
| 0.50 / 0 | 2.20 | 5.48 | 7.30% | 8.74 |
| 0.50 / 1 | 3.76 | 7.83 | 27.90% | 7.70 |
| 0.40 / 0 again | 2.07 | 5.29 | 6.18% | 8.47 |

In the first and last clips 98.81% and 98.88% of the checks that used
native opacity agreed with raster depth within 1%. The higher cutoff
gave 99.15% with dithering off. The original dither bypassed the
native texture path, so its comparison uses the pictures only.
Keep 0.40 / 0. The [earlier clump measurements](#where-the-meadow-darkens)
show stronger enclosure at the roots. The [held camera test](#scenery-opacity-with-the-clock-stopped)
also favours zero dither. No extra darkening by blade height.

### Same-frame wind comparison

The private probe copies the actual instance descriptors immediately
before checking depth, after the game's rendering for that frame.
It builds a second TLAS with the three original static BLAS addresses
substituted for the six animated slots. The transforms, masks, UVs,
material records, instance order and all unrelated geometry are identical.
Both traces use the same jittered camera ray and the same raster depth.
For sunlight, both start on the game's surface, with a 1 cm minimum
distance along the sun direction. Sky rays have no sunlight check.

Count a camera sample if **either** trace hits an affected slot.
This includes rays that miss the moving leaf and reach something else.
Agreement means within 1% of game depth, or both sky. A gain corrects a
previous mismatch. A loss breaks a previous match. Each sample counts once
per check, so these repeated observations depend on framing and time held.

| Route | Checks | Affected samples | Still | Live | Gains | Losses | Changed sun visibility / affected sun rays |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| PT gate, turn, approach and retreat | 186 | 93,934 | 90.30% | 95.34% | 6,375 | 1,640 | 0 / 66,448 |
| RT gate through sunlit climb and pan | 216 | 159,640 | 57.26% | 95.10% | 62,771 | 2,362 | 23,683 / 68,032 |

In `nr31-vpair`, start at the Gongaga gate, yaw 35°, pitch −10°.
Look towards 75°, then 5°, turn left and right, face 35°, walk for
four seconds and back up for two. Most of the affected leaves beside
the road sit in shade. Another surface blocks the same rays even
when a leaf moves away.

In `nr31-vsun`, walk four seconds from the same start. Look at 20°,
−53° and 137°, then face 26° at pitch −15° and walk another 3.2 seconds.
At (13758, 250584, 3769) turn to 52° and tilt down 20°. Hold, pan
and return. The climb interval including the hold after walking went
from 56.70% to 94.85%. The pan interval went from 43.72% to 94.93%.
Prefab 12 accounted for 115,319 affected samples in RT and prefab 13
for 43,262. Prefab 7 accounted for 1,059 and only five net corrections.
Some short views had small losses. Several saw no animated hits at all.
The tests cover these plants and views only. No camera classification
or sun visibility changed on rays outside the respective unions.
Changed sun visibility alone cannot establish shadow accuracy.

### Wind cost and fallback

Each of the six plant BLAS builds or refits has its own 256-byte aligned
span of scratch space inside the scene region. Each span covers the
larger of the build and update requests. One UAV barrier follows the
batch. The previous path shared a single span and used six barriers.
The total scratch pool stays the same. Failure to reserve all regions
returns the partial reservations and leaves the ordinary geometry in
use. The placement pass always receives an explicit no-override value
in that case.

In `frame_capture_test --gbv`, allow only three MiB of triangle storage
so the first set of poses including the tree fits and the second cannot. Check all five
allocators against the wind-off state and verify a later normal startup
on the same manager. The test also checks aligned, sufficient space for
all seven builds in each region.

For `gongaga-31/v12/trial-1` hold (10693, 247991, 3545), heading 75.2°,
pitch −10°, PT Performance with RR and fixed 2× generation. No film
or depth dumps. Cycle five-second blocks in the same build, with the
previous serial path reusing the first scratch address. Use seconds
1.0–4.6 of complete blocks only. PresentMon saw alternating generated
and rendered frames and the camera did not drift.

| Plant geometry | Rendered intervals | Mean ms | Weighted mean of block p95s | GPU busy per pair, ms |
| --- | ---: | ---: | ---: | ---: |
| Static | 983 | 25.398 | 26.527 | 25.348 |
| Live, serial | 834 | 25.691 | 26.711 | 25.619 |
| Live, batched | 840 | 25.503 | 26.680 | 25.463 |

Across six complete cycles the batch saved 0.264, 0.027, 0.185,
0.341, 0.119 and 0.196 ms against serial, median 0.191 ms.
Relative to static the median cost was 0.132 ms, with two negative
differences. The last static block contributes only to the pooled
figures. The full run peaked at 12,785 MiB of dedicated GPU memory.
These are measurements at one view. The timing build reserves the
wind ranges in all three modes.

### The low branch beside the climb

In 0.0.12 `FoliageWind` defaults to 1. Set it to 0 and restart for the static comparison.

At the end of the four-second walk, face 26° and look down 15°.
Walk 2.06 seconds, settle, then walk another 0.55 seconds. Watch
the lower tuft of leaves against the trunk just to the right of
the compass. In `nr31-vdir`, camera (13318, 250383, 3768), yaw
26.4°, pitch −14.6°, leave the clock running. RT Performance with
RR, 1080p to 4K. Read the final HDR10 picture and the actual sun
visibility returned by DirectLightPT at the same present. A tap in
the separate sun pass saw no draws in this mode and is excluded.
Use the 185 × 95 internal pixels starting at (1115, 190) and the
corresponding 370 × 190 output rectangle.

With the three weighted plants following the wind the mean brightness
of that patch went from 4.65 to 17.43 nits (5th to 95th percentile
of 216 frames in 25 seconds). Sun visibility and brightness correlated
at 0.985. The pattern repeated about every two seconds. With all three
plants at rest the same figures were 4.68 to 17.45 nits in 172 frames.
Stop the clock and cycle the static, serial and batched versions.
Mean brightness stayed between 12.93 and 13.13 nits over 292 frames.
This tree needs a different animation.

In `nr31-vids` an extra pair of closest-hit rays identified the
instance, mesh record and primitive in the camera and sun directions.
Use the regular alpha test. The sun ray starts where direct lighting
starts its first sample. The mesh carrying the leaves accounted for
99.76% of the sun hits within 15 cm. The material uses shading model 1.
Track the depth error of camera hits on this mesh where the game's
surface is 960 to 1240 cm away. In the 15% of pictures with least
sun the mean of the per-picture median errors was −8.36 cm. In the
brightest 15% it was −0.88 cm. A ray starting inside the stationary
copy can hit the very triangle it is meant to light.

RenderDoc frame 25557, masked prepass 4242, element 0, group
`8d592a035471e927`, identifies the tree as point 510 of 735. The
two materials of prefab 15 use meshes 30 and 31. In the full cut
from events 3519, 3561 and 3583 they have 22,458 and 17,064 triangles.
As in the palm probe, deformation type 1 stores a displacement per
control per frame. The 12 frames have 17,492 controls each. Interpolate
the measured keys at the game clock and apply the view-dependent fade
before rotating the placement. The clip and index ranges have separate
checks from the triangle order of the current generation. Only the
nearest eligible tree among points 507 to 524 gets the extra BLAS.
Other trees and unavailable detail levels keep their ordinary geometry.

Dump the original prepass buffers including the full deformation
stream. Export the culling chain with `CHAIN=3519,3561,3583` using
`tools/rdc/export_cut_reference.py`. Run `tools/rdc/test_foliage_pose.py`
as in the [plant replay](#live-gongaga-wind-on-nearby-foliage),
passing this prepass, cut and the same executable. At both clocks
the largest coordinate error was 0.000123 cm or less. The largest
movement in 317 ms was 7.54 cm. The replay also checks a corrupted
clip, untouched originals, indices of the replacements, UVs, material
records and albedo slots.

For the RT repeat `nr31-vtree1`, match the branch to `nr31-vids` by
the fork of the tree. The camera moved about 26 cm between runs.
Measure internal rectangles (1115, 190) and (1173, 180) respectively.
Each run has 143 pictures, one per three rendered frames, covering
about 12.5 seconds. The first two columns average the per-frame
fraction of leaf hits meeting the camera criterion above. Brightness
uses the entire rectangle.

| Ray geometry | Within 1 cm | Over 3 cm too near | Mean nits, 5th–95th percentile |
| --- | ---: | ---: | ---: |
| Resting tree | 12.13% | 56.84% | 5.54–17.98 |
| Animated tree | 96.29% | 0.38% | 14.78–17.77 |

The branch still changes brightness when it turns. No change to sun
bias, ambient light, alpha thresholds or the game's visible animation.

### Same camera with path tracing

In `nr31-vab` stop at (13321, 250382, 3769), heading 26.3°, pitch
−14.6°. PT Performance with Ray Reconstruction at 4K from 1080p. Keep the clock running throughout. Film
455 rendered pictures over 27.73 seconds, one every two rendered
frames. Each five seconds switch which poses are applied. Use the
capture timestamps to keep seconds 0.65 to 4.85 of each interval,
including the partial last interval. The three modes share the same
binary, camera and lighting. The game keeps animating the visible leaves.

Take the 370 × 190 output rectangle starting at (2197, 377). For each
picture measure its mean luminance and the fraction of pixels darker
than 5 nits. This threshold describes the picture only. Some leaves
are naturally dark. Both ranges below are 5th to 95th percentiles.

| Trace geometry | Pictures | Mean brightness in nits | Dark area |
| --- | ---: | ---: | ---: |
| All at rest | 139 | 5.60–17.74 | 32.7–71.8% |
| Three weighted plants | 137 | 5.61–17.78 | 33.0–71.6% |
| Plants and tree | 102 | 15.29–18.43 | 29.0–32.4% |

The span of the mean brightness fell by 74%. In the first complete
intervals the lowest and highest frames are 18 and 30 with static
geometry, 213 and 227 with the tree. Compare the whole sequences,
including the moving highlights on the tips. These are different
moments from one camera, so individual leaf positions need not match.

After the film, leave the camera alone. In the next 105 seconds
record PresentMon QPC times and GPU busy time, with no film or
depth checks. The trace contains one present per rendered frame.
Its 33.46 Hz agrees with the game's 33.47 RR evaluations per second.
The lightest present used 28.44 ms of GPU time. There are no
alternating generated presents here. Retain seconds 1.0–4.6 of the
complete five-second blocks clear of the start and end of recording.

| Geometry | Rendered intervals | Mean ms | Weighted mean of block p95s | GPU busy, ms |
| --- | ---: | ---: | ---: | ---: |
| Static | 721 | 29.780 | 31.367 | 29.732 |
| Three plants | 718 | 29.882 | 31.578 | 29.809 |
| Plants and tree | 834 | 29.928 | 31.534 | 29.878 |

At `gongaga-31/v12/branch-1` the six paired differences from static
to all four were +0.250, +0.017, +0.214, −0.016, +0.204 and +0.294 ms.
Median +0.209 ms. The additional tree alone had a median difference
of +0.025 ms against the three plants, with two negative differences.
An extra block of all four contributes only to the pooled figures.
Dedicated process memory peaked at 12,051 MiB. This compares per-frame
work with the same memory reserved in every mode. The wind clips take
about 3.58 MiB of the existing work pool including the staging copies.
Each scene region also reserves 58,214 triangles, seven BLASes and
their scratch space. Check memory pressure again on smaller cards.

### Preview route checks

The local 0.0.12 preview uses binary `767021c22e904ea7`. Leave
`FoliageWind` at its default. For the gameplay routes enable
`CheckVegetation` for asynchronous depth comparisons. Compare packed
and native opacity at the same pixels. Count a match within 1% of the
game depth. The wind counters refer to the three weighted plant types.
Use the [separate tree probe](#the-low-branch-beside-the-climb) for
the branch.

- Gongaga, `nr31-vship`. In 141 checks, agreement over 2,466,859
  samples rose from 83.40% to 93.94% with the native sampler.
  Beyond 20 m, 366,055 samples went from 80.90% to 92.52%.
  Wind hits matched on 34,594 of 35,517 during the approach and
  25,645 of 26,791 during the turn. Stand at (13426, 250438, 3767),
  yaw 26.4°, pitch −14.6°. Repeat the 370 × 190 measurement at
  (2245, 407) on all 170 pictures of `tree`. The 5th and 95th
  percentiles are 15.71 and 20.03 nits, with 30.25% to 33.14%
  dark area. The swing into deep shadow did not recur.
- Costa del Sol, `nr31-vcoast`. From (217874, −113037, 1023)
  face −32°, pitch +10° for the palm. Lower to −10° for the
  lagoon turn and sidestep. The four PT films cover 592 recorded
  frames including the wall. The 300 × 142 rectangle at (405, 167)
  in the native-resolution palm crop had 11.95% to 14.34% dark area
  over 132 frames in 2.32 seconds. No single-frame flash on the frond.
  Shoreline reflections remained visible in motion. There were no
  eligible sampler comparisons in 180 checks. This is a visual
  regression check. Palm ray geometry stays static.
- Corel, `nr31-vcorel`. Three PT turns at the fence before fast
  travel, 204 pictures each. Native depth agreement over the route
  went from 86.89% to 99.00% on 2,977,257 samples. Beyond 20 m,
  738,340 samples went from 89.67% to 98.73%. Nearly all the
  eligible samples came before the road. At frame 68 of `sweep`
  the median horizontal motion changed from −5.08 to +5.04 pixels
  per picture. Inspect 67–69 together. The camera reversed there.
- Fast travel on foot to the Chocobo stop by the ruins. Check for
  (155445, −80298, 3537) facing 20°. Walk toward 144° and move left
  while facing 85° to reach the rock. From (154826, −78812, 3333),
  yaw 88.5°, pitch −11.6°, turn left for 2.1 s then right for
  2.1 s at one mouse count per 10 ms. Compare `road` (268 frames)
  and `still` (120). At 960 × 540 align the 125 × 91 road patch
  from (189, 294) by affine ECC against the first frame. Minimum
  correlation 0.935. Average PQ luma on a 0–255 scale in three
  22 × 12 rectangles starting at x = 249 and y = 319, 331 and 343
  in the registered frame. Largest absolute step across the three
  was 0.35 moving and 0.05 held. This checks the finished picture
  near the earlier traced view. The [original pulse](../../docs/harness-issues.md)
  with capture off still needs a matched comparison before RR.
- Chapter 11, `nr31-vforest2`. Repeat the [unfilmed PT timing route](#chapter-11-forest-timing)
  with the FG-off device profile and an empty `DumpFolder`. Discard
  `nr31-vforest` for timing because fixed frame generation was on.
  The eight retained windows passed 239 of 239 scene checks and
  placed every eligible point (57,344 to 67,771). Median window
  means were 33.43 ms per present and 21.182 ms for the add-on.
  Peak reported usage was 13,131 MB with at least 1,012 MB left
  in those windows. As in earlier runs the cut needs attention.
  Six of 66 entry checks failed. On return to the airfield all
  35 checks passed but only 241,755 of 361,844 eligible points were
  placed on the last readback. Gameplay traversal is still open.

## Image stability

### Sampling noise in Kalm

Use the Chapter 2 inn start (`kalm_ch2_start`) without moving the camera.
Set Full RT Performance with Ray Reconstruction F from 1920 × 1080 to
3840 × 2160, HDR10 on and frame generation off. Enable `ShowState=1` for visual checks. Hold game time after the
party settles. Let reconstruction run for another 120 presents after
each switch and record every present. Check for cuts, dropped or repeated
frames and a consistent pose before comparing. These are image tests.
Timing a run with readbacks would include the recorder.

In `noisesolo` each step recorded 144 frames of the native HDR10 rectangle
from (1344, 256) to (3008, 832). Compare capture override `pairs=1`
(the earlier Performance shader) with `pairs=0` (one independent ray
per scenery pixel), both with `quality_mask=0`. Repeat in reverse order.
Section 3.5 of the [NVIDIA DLSS-RR Integration Guide](https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS-RR%20Integration%20Guide.pdf)
discusses spatial and temporal correlation. Remove both the shared ray
and the 3 × 3 sampling pattern. Keep within-pixel stratification for
multiple rays, with a fresh scramble per pixel and frame.

Run `kalm_stability.py <folder> paired single single2 paired2 --box wall`
with the analysis Python in `RayTracing/tools`. Repeat with `left`, `hair`
and `tips`. Average the two readings for each setting. The measure is
the median temporal standard deviation of 8 × 8 block means after
subtracting the crop mean in each frame, in PQ units multiplied by
10,000. A uniform exposure drift cancels out. Lower means less local
boiling. It does not measure isolated dark pixels.

| Area | Paired | Independent |
| --- | ---: | ---: |
| Wall left of the pictures | 10.40 | 7.63 |
| Wall near the left edge of the recording | 15.25 | 10.70 |
| Hair | 7.42 | 7.10 |
| Hair tips | 10.20 | 8.23 |

In separate GPU readbacks of the first wall area, the correlation of
input noise six render pixels apart fell from 0.1102 to 0.0003. Mean
input luminance changed from 7.544 to 7.540 in scene units. This
comparison alone leaves substantial noise on both hair and plaster.

The other wall area lies vertically below the minimap, right of the
pictures and above the luggage. Use `--box grid` on a native crop from
(3168, 648) to (3680, 840). Measure (3200, 682) to (3632, 794),
excluding the HUD and taking whole periods. The four Fourier components
at (1/8, ±1/8), (1/4, 0) and (0, 1/4) cycles per output pixel measure
a pattern locked to the screen. Combine their RMS amplitudes in the
mean image and divide by mean luminance. A strong stationary grid can
coexist with little temporal change.

In `wallgrid`, 48 consecutive reconstruction calls covered all 32
jitter phases without a reset. The pattern appeared in the reconstructed
image before the game's post-processing and HUD. The guide textures and
input colour lacked matching fixed peaks. In the displayed image the grid
measured about 3.8%, then 0.06% with game lighting, then 3.8% again.
Preset D still showed it. In `noisegrid` (120 frames per setting)
RT Performance measured 4.23% and 4.27% on the return, RT Quality 3.33%,
four-ray PT 2.13% and eight-ray PT 1.31%.

A shader diagnostic (`noisewray`) recorded 1,866,240 first rays in a
216 × 60 rectangle over 144 consecutive frames. Hits beyond 15 m
made up 1.39% of rays, 62.1% of diffuse energy and 98.4% of its
second moment. Almost all that distant energy came from daylight.

### Sampling directions to bright surfaces

Use four azimuth sectors per 32 × 32 render pixels to separate bright
directions. Draw half the rough dielectric rays from the original
diffuse/GGX distribution. For the rest, choose a direction uniformly
from a cone picked among the previous frame's valid directions. The
cone half angle is about 8°. Count every overlapping cone in the
mixture density for both lobes. Even when a proposal comes from a
different surface, the current pixel traces the ray and evaluates all
visibility and radiance itself. There is no colour history in this pass.
The two banks of directions cost 2 MiB. Discard them at cuts. Use only
the original distribution if no cone fits above the shading plane or
the sky is at most three stops above white.

In the one-ray experiment `noisedir2`, the grid went from 3.41% to
0.91% and back to 3.30%. Wall motion went from 10.23 to 5.42 and back
to 11.73. Using two rays with one draw from each distribution gave
1.17% and 4.34. Keep the single ray in Performance. The corresponding
GPU diagnostic `noisedirray` recorded 144 frames per step at heading
169.8°, pitch −7.9°. Each column is the mean of two steps, with the
controls first and last.

| First diffuse ray | Independent | With directions |
| --- | ---: | ---: |
| Mean contribution in scene units | 25.113 | 25.203 |
| Standard deviation | 289.8 | 154.1 |
| Rays reaching hits over 15 m away | 1.40% | 12.38% |
| Fraction of diffuse energy from those hits | 58.52% | 58.54% |

The magnitude of horizontal input noise correlation at lags 1, 3, 6,
12, 16 and 32 render pixels stayed below 0.002. The GPU test
`fit_seen_test --part lighting --gbv` also checks a pair of overlapping
cones, a disjoint cone, a direction below the horizon, the integral of
a white diffuse lobe and its mean cosine.

Check temporal correlation in the same first-ray readbacks. Subtract
the first 72 frames from the last 72 at each pixel, in order. This
removes the fixed spatial signal without subtracting a temporal mean
estimated from the same short sequence. For each offset compare the
two overlapping parts of this difference sequence by dividing their
dot product by the product of their lengths. At lags 1, 2, 4, 8,
16 and 32 frames the magnitude stayed under 0.0014 in both runs
with direction sampling. This checks a limited set of correlations.

### Visibility on hair

In `noisehairray`, the middle of the hair saw about 69.4% of the
hemisphere open with both one and four rays. Mean nearby diffuse light
changed from 3.52 to 3.48. The distant estimate rose from 27.83 to
35.89 before reconstruction. The multi-ray calculation moved the probe
lookup toward the open directions and weighted their light differently.
In Performance, average four visibility tests of the same distant lobe
that the original single ray used. This preserves the estimator for
both diffuse light and the strand reflection. Quality keeps its
directional estimate.

In `noisestrand3` the original readings bracketed the test. At the
centre of the hair, local motion went from 5.96 to 4.68 and back to
5.93. Mean brightness was 20.54, 20.78 and 20.60 nits. At the tips
motion went from 7.26 to 6.35 and back to 7.26, with 14.25, 14.13
and 14.01 nits. At a different angle in `noisestrand2`, heading 138.2°,
the usual crop contained the fireplace. Use (1752, 320) to (1856, 512)
for hair and (1656, 328) to (1744, 512) for its edge. Motion dropped
18% and 34% respectively in these two areas. These are held views.

### Repeating the Kalm wall test

The combined shader in `noisegridday` used the camera at (61429,
−104078, 12443) looking at heading 169.8°, pitch −7.9°. Keep daylight
sampling on for all presets and use `pairs=1` in RT Performance for the
historical scenery control. No changes to RR preset F. Record 120 frames
per step after 120 settling frames, in the order below. Run
`kalm_stability.py <folder> old live gi2 quality pt1 pt4 live2 old2 live3`.
All figures are on the wall above the luggage.

| Step | Grid, % | Local motion | Mean nits |
| --- | ---: | ---: | ---: |
| Paired control | 4.19 | 21.68 | 7.39 |
| Full RT Performance | 1.30 | 3.35 | 7.58 |
| Full RT with Quality GI only | 1.06 | 2.95 | 7.24 |
| Full RT Quality | 1.05 | 3.13 | 7.12 |
| PT Performance | 1.16 | 3.18 | 7.08 |
| PT Quality | 0.86 | 2.75 | 6.99 |
| Full RT Performance | 1.15 | 3.54 | 7.02 |
| Paired control | 4.36 | 17.62 | 6.73 |
| Full RT Performance | 1.34 | 3.28 | 6.92 |

The two paired controls averaged 4.27% grid and 19.65 local motion.
The three independent Performance runs averaged 1.26% and 3.39. A
faint pattern remains. The measured improvement applies to this view.
The light level drifted over the sequence in both modes. Compare
absolute brightness against the first-ray test above and judge
motion separately in moving scenes. The add-on's GPU timers during
these captures rose roughly 1 ms in Full RT Performance relative to
the paired controls, both with the revised hair shader. Remeasure
without capture for release performance.

### Gongaga after the sampling change

In `nr31-gatefirst` the camera stayed at (10260, 248293, 3545),
heading 35°, pitch −10°. Repeat the [full-resolution gate check](#full-resolution-check-in-0011)
with the new sampler, current wind settings and frame generation off.
Use `gongaga_flash.py <folder> --ground --step <name>`. Count a dip when
green falls below 25% of the dimmer of the two references. The 50%
column includes these severe dips.

| Step | Scored frames | Frames below 25% | Samples below 25% | Frames below 50% |
| --- | ---: | ---: | ---: | ---: |
| PT Performance | 636 | 1 | 21 | 3 |
| PT Quality | 646 | 0 | 0 | 0 |
| RT Performance | 696 | 2 | 9 | 2 |
| RT GI Quality | 696 | 0 | 0 | 0 |
| RT Performance again | 616 | 1 | 12 | 2 |

The two RT Performance steps had 3 severe frames and 21 severe samples
over 1,312 scored frames. The earlier paired `nr31-sp3` had 1 frame and
42 samples, with live wind off. The earlier `nr31-w15normal` had 10
frames and 578 samples. These short runs at different times cannot
establish a change in the rate. In PT Performance, frame 117 at
(1149, 1131) went from 31.69 to 4.96 and back to 31.69 nits. The sky
in this outdoor scene was below the threshold for the daylight cones.
Keep tracking isolated dips separately from the grid in Kalm.

### First-frame energy after the sampling change

Keep the 30 m sheet, black sky and divider test. The sky here keeps
the new daylight proposals off. After switching to independent scenery
samples the one-seed comparison at frame 5000 went from 546.48 to
565.64, a 3.5% difference. With 2,376 upper pixels and variance
1,282,547 the standard error of the single-ray mean is about 23 scene
units, over 4% of its level.

Compare paired first frames with independent frame seeds 5000–5015.
Reset the cache for each picture and keep the probes and exposure
fixed. Keep the 2% limit on the mean, the variance limit and the
checks on pixels outside the target. Across 38,016 eligible samples
the means were 564.002 and 564.011. Variance fell from 1,352,491 to
397,104. No change below the divider. The 30 cm control still had
9 changes among 4,752 pixels. Check the extra character queue against
the actual material IDs, including hair, and require unique entries.

### Chapter 12 flight with the revised sampler

One fresh launch of the private 0.1.0-rc.6 package, ZIP digest prefix
`2f94e5824f3ebae4`, add-on `198b105b826f2578`. Use the
[earlier setup](#flight-timings-for-0016) for Full RT Performance with
frame generation off, the same device profile, no video or diagnostic
readbacks and the interval from 3 to 146 seconds. PresentMon recorded
6,974 frames. The mean was 48.77 FPS and the slowest 1% ran at 23.19 FPS.
GPU busy averaged 20.33 ms. Ten intervals exceeded 50 ms, the longest
76.15 ms. Of the 143 one-second bins, four contained fewer than 30
presents, starting at 36, 86, 87 and 88 seconds. The minimum was 28.

This misses the proposed 55 FPS target. The previous three flights
averaged 49.9 FPS with no such low bins. Several renderer changes
separate the builds. This single flight cannot isolate the cost of the
new sampler. Repeat the full timings for the release build.

### The first two frames with an empty cache

The `kalm.player` replay in Full RT Performance clears the bounce
cache, uses frames 58000 and 58001 and compares mean light with frames
58032–58039. The first pair in 0.1.0-rc.6 reached 92.85% of settled
light, below the 93% minimum. Three repeats with the same frame numbers
gave the same result. A cut with a populated cache is a different test.

Repeat the first pair after the 40 original frames. Clear the cache for
each pair, use the original probe schedule and increase the starting
frame by 127 per pair. Use 16 pairs altogether, including the original.
Keep the initial eight settled frames as the reference for each build.
This varies the draws even when the camera and the scene stay fixed.

| Kalm replay | First frame | Second frame | Both | Pairs outside 7% |
| --- | ---: | ---: | ---: | ---: |
| Previous sampler | 90.0% | 97.0% | 93.5% | 4 of 16 |
| Extra bounce on a cold start | 98.7% | 97.3% | 98.0% | 0 of 16 |

When there were no static cells to update, the first scenery hit
traced its own lighting but the second hit took only the probe estimate.
Evaluate the sun and lamps at the second static hit as well and trace
one more cosine ray. Keep the second lookup read-only. This only
applies to the scenery pass when the cache update list is empty.
The same trial gave 99.0% on the street and 97.8% on the ship for
the two-frame means. All 16 pairs in each view met the limit.
Keep the original two-frame test and the 7% limit in the suite.

The street comparison against the earlier shared rays also exposed a
sign error in the test. The signed sum of nearby covariances divided
by the pixel variance went from −0.0644 to −0.0030. Compare magnitudes
when checking for an increase in dependence. Keep the signed values
in the report and the limit of 0.05 on the increase. Apply the same
1.15 block noise limit to all presets now that Performance uses
independent samples.

### Kalm wall repeat in 0.1.0-rc.7

Use the [same nine steps](#repeating-the-kalm-wall-test). The camera in
`noisegridrc7` matched at (61429, −104078, 12443), heading 169.8° and
pitch −7.9°. The 1,080 measured presents included two historical controls
and three runs of the revised Full RT Performance sampler. The other
four steps exercised the higher sample counts.

| Full RT Performance | Grid contrast | Local motion in PQ × 10,000 |
| --- | ---: | ---: |
| Paired controls | 3.422%, 3.379% | 15.881, 14.107 |
| Revised | 0.981%, 0.920%, 0.933% | 4.205, 3.391, 3.266 |

Within this run, grid contrast dropped 72.2% and local motion dropped
75.9%. Compare each revision with its own controls. The controls
varied between launches, and the settled wall tells us little about
the effect of the extra bounce when the cache is empty.

The add-on GPU timers in this capture averaged about 8.38 ms for
the paired controls and 9.25 ms for the revised sampler. Average the
one-second reports inside each step, skipping the first 1.4 seconds
of the transition. Give each step the same weight. Both cases include
the revised hair shader and the recording overhead.

All 25 GPU validation cases passed. The [cold-start change](#the-first-two-frames-with-an-empty-cache)
altered the light in both arms of the [divider test](#first-frame-energy-after-the-sampling-change).
Over 38,016 upper pixels, the single-ray and extra-sample means were
746.932 and 746.393. Variance fell from 1,819,292 to 536,417. No
changes below the divider. With the near sheet 9 of 4,752 pixels
changed. This was the only normalized report to differ from rc.6.

### Daylight after a cut in Kalm

The six-cut `kalm.cuts` test in 0.1.0-rc.7 failed the 5% mean light
limit for frames 4–11 after cutting to an entirely new place in PT.
This compares diffuse light before Ray Reconstruction. It measures
a different condition from the [stationary wall](#repeating-the-kalm-wall-test).

Use the [cut recording](#full-capture-set) with
`--place-cuts 18 --cut-seed 1232` and the same captured geometry and
lamps. Repeat with 36 cuts and seed 3714. For a recording with the
ordinary lighting settings, use the following command to see where
the mean changed.

```powershell
python RayTracing/tools/cut_light.py --whole "$root/kalm.cuts/player_cuts.bin"
```

The report uses all tiles whose settled luminance exceeds 2% of the
picture mean, including noisy tiles left out of the steady sample.
It sums light before taking ratios, as in `RunPlayerCuts`. Left,
middle and right show the contribution of each screen third to
the change in the whole picture in percentage points.

In the first 18 cuts at offset 1232 the initial build was 5.10% bright
on frames 4–11. The left third contributed +5.36 points. The rest
contributed −0.26. Holding the eye adjustment at 8× gave +7.34%.
Disabling it gave −1.33% but lowered settled light from 69.33 to
45.35 nits. Keep the adjustment. The shader that requests extra
probe updates after a cut was only requesting the probes used by
characters. `EyeRaise` also reads them at nearby static surfaces.

In the 18-cut trial with all visible surfaces included, frames 1–3
were 5.23% dim and the median number of probes updated immediately
rose from 152 to 275. A 9 m radius in the finest cascade also missed
the limit. Re-evaluating exposure on the first frame did not correct
it. In 0.1.0-rc.8 request extra samples for surfaces within six cells
of the camera in the nearest cascade (6 m), when the outdoor sky is
over three stops above the picture's white. Use the normal and view
offsets of the actual irradiance lookup. Keep the character requests
and existing cap. The median count at the cut was 193, with a
maximum of 204 on the first set.

| Frames | 18 cuts, offset 1232 | 36 cuts, offset 3714 |
| --- | ---: | ---: |
| 0 | +3.50% | +5.57% |
| 1–3 | −0.53% | +1.53% |
| 4–11 | +3.19% | +3.30% |
| 12–27 | +2.97% | +2.67% |
| 28–59 | +2.22% | +1.74% |

These are means over cuts with the new shader, using the uncut controls
in each recording. Both sets passed the original limits on the means.
The second set ranged from 0.81× to 1.55× on the first frame, and
0.87× to 1.14× over frames 4–11. This spread matters for individual
shots. A single camera cut in the game cannot rule out a flash.

### Validation in 0.1.0-rc.8

The fast checks, all 25 GPU validation cases and 11 targeted replays
passed. The normalized GPU reports matched rc.7. Fifteen matched
the older repository baseline. On the original six cuts to a new
place in Kalm, PT light averaged 97.1%, 96.9% and 103.2% of settled
light on frame 0, frames 1–3 and frames 4–11 respectively. The
[extra daylight samples](#daylight-after-a-cut-in-kalm) brought
the last group within the unchanged 5% limit.

Repeat the [stationary wall test](#repeating-the-kalm-wall-test) in
`noisegridrc8`. The position, heading and pitch matched. Of the
1,080 measured frames, 240 used the paired control, 360 used Full RT
Performance and 480 covered the four other settings.

| Full RT Performance | Grid contrast | Local motion in PQ × 10,000 |
| --- | ---: | ---: |
| Paired controls | 3.401%, 3.401% | 15.864, 16.900 |
| Revised | 1.017%, 0.933%, 1.056% | 3.841, 3.149, 4.339 |

The mean grid contrast fell 70.5% and local motion fell 76.9%.
Full RT Quality measured 1.054% and 3.496 in the same run. A faint
pattern remains in both modes. The add-on GPU timings averaged
8.11 ms in the controls and 9.06 ms with the revised sampler, using
the [same timer windows](#kalm-wall-repeat-in-010-rc7) as in rc.7.
Both sides include recording and the revised hair visibility.

Check how much plaster detail survives independently of those four
grid frequencies. Average each step in linear light, divide by the
mean for the crop and subtract a Gaussian blur with σ = 6 pixels.
Zero the four grid frequencies and their conjugates in the Fourier
transform, then transform back. Measure the RMS difference from the
Full RT Quality step and the Pearson correlation. Average scores by
step. The difference fell from 2.02% of mean brightness to 0.79%.
Correlation rose from 0.930 to 0.981. With PT Quality as the reference,
the difference fell from 2.11% to 0.77%. These are comparisons of
detail in a held shot. They cannot establish the true light level or
how the wall looks during a turn.

Run one Chapter 2 opening in PT with the candidate. Use the
[inn door check](recon.md#door-edge-flash-in-rt-2026-12-30) on
`kalmopening8`, six cuts with 32 consecutive HDR10 presents apiece.
Across shot 5 the greatest one-frame increase at the jamb was 5.1%
at frame 5, within the 25% limit. Across the entire recorded strip
(rows 630–1199 at 3840 pixels wide), the greatest increase in mean
light was 0.91% and greatest drop 0.08%. This covers one short moving
shot. It cannot exclude local flashes elsewhere or check the size of
a jump from an unrelated preceding shot.

The private archive `b4d3a6107d7b22f5` passed extraction, load and
restart checks. The add-on `a97cf4c2cc011f16` was the one used for
the wall, opening and [Chapter 12 flight](#chapter-12-flight-with-the-revised-sampler).
One unfilmed flight in Full RT Performance at 4K HDR, DLSS Performance,
frame generation off, gave 6,972 presents in seconds 3–146. Mean
48.75 FPS, slowest 1% at 23.69 FPS, GPU busy 20.32 ms on average.
Twelve intervals exceeded 50 ms, the longest 81.72 ms. The seconds
starting at 86 and 88 each contained 29 presents. The single rc.7
flight gave 48.77 and 23.73 FPS, with 29 presents at 86, 87 and 88
seconds. All three revisions remain below the proposed 55 FPS target.
These single flights do not replace the full timing series.

### Indirect light on hair inside the Tiny Bronco

In the [flight](#chapter-12-flight) at 4K HDR, DLSS Performance,
Full RT Performance with RR and frame generation off, follow shots
15, 17 and 25 from the same cut anchor as `tools/check_cabin.py`.
In rc.8 capture 36 consecutive presents from each cut. Then hold
the clock, leave 96 settling frames after each change and measure
80. Use `broncohair8` for Cid and `broncohair8b` for Cloud and
Aerith. For example, from the repository root run

```powershell
python RayTracing/tools/kalm_stability.py captures/road01/broncohair8 cidbase cidquality cidnogi cidagain cidgame --rect 1812 216 2100 328
```

The local motion measure is the [temporal variation of 8 × 8 block
means](#sampling-noise-in-kalm). The boxes below are specific to
these poses. A few frames of movement can put Cid's goggles into
the hair sample.

| Character | Left, top, right, bottom | Performance | Quality | GI off | Performance again | Game |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Cid | 1812, 216, 2100, 328 | 96.08 | 130.47 | 2.22 | 96.69 | 1.69 |
| Cloud | 1320, 360, 1608, 504 | 54.36 | 45.53 | 1.73 | 51.11 | 1.99 |
| Aerith | 1920, 348, 2016, 612 | 51.96 | 56.24 | 1.74 | 52.21 | 1.20 |

Switching off traced GI alone left the shaded hair much too dark.
Switching off reflections alone gave 165.48, 48.30 and 130.53.
Cid's sunlit hair measured 6.30 in the first Performance sample.
Aerith's ribbon measured 1.80. The noise concentrates in hair lit
by bounce light.

In the diagnostic build `broncotrace8` hold each shot at about 1.05 s.
Read back 104 consecutive contributions per pixel in each step at
1920 × 1080 before reconstruction. Restrict the sample to pixels
classified as hair throughout the step. The camera's estimate of
daylight reaching it relative to the static probes (`EyeEnclosed`)
was 0.02, 0.02 and 0.04. In the Kalm wall comparison it was 1.

| Character | Stable hair pixels | Open rays | Diffuse light from distant probes | Share of temporal variance |
| --- | ---: | ---: | ---: | ---: |
| Cid | 4,035 | 1.75% | 54.0% | 96.3% |
| Cloud | 6,385 | 3.98% | 87.3% | 98.1% |
| Aerith | 4,401 | 6.65% | 70.6% | 68.6% |

For the last column subtract the time mean per pixel. Divide the
covariance of the distant contribution with the total by the variance
of the total. Here the probes receive exterior daylight. Most rays
hit the aircraft or another moving surface. The few escaping rays
bring back a disproportionate share of the light.

In rc.9, when `EyeEnclosed` is below 0.25 and the moving-wall check
is active, give the four-ray Performance hair estimate eight more
visibility samples. Each pixel draws its own directions. Average all
twelve for the open fraction and keep the first four for nearby
lighting. Keep the existing response to a missing probe. If an opaque
moving surface blocks a ray and no static geometry beyond the probe
radius could intervene, skip the more expensive near-field hair and
material queries. Otherwise check the same masks, hair transmission
and cracks as for a full ray. Quality retains its directional estimate.

### Testing the cabin visibility estimate

For `broncovis8` hold the clock at about 1.05 seconds and average
104 frames after 104 settling frames. Compare four full rays, sixteen
full rays, then four full rays with 12, 20 and 28 extra visibility
samples and finally the original four. Sixteen full samples raised
the measured add-on GPU time on Aerith from 17.35 to 40.56 ms. The
first visibility implementation still cost 38.21 ms. Tracing through
nearby hair to discover a closed wall was expensive even without
evaluating light there.

In `broncofast8`, start a fresh game with the early blocker check
enabled. Measure 112 frames after 112 settling frames at each step.
Use the following order.

| Step | Full samples | Extra visibility | Opaque blocker test |
| --- | ---: | ---: | --- |
| live | 4 | 12 | On |
| slow | 4 | 12 | Off |
| v12 | 4 | 8 | On |
| old | 4 | 0 | Off |
| repeat | 4 | 12 | On |

Run the following checks with the analysis Python from the root.
All three use the same [motion measure](#sampling-noise-in-kalm)
as the wall. Verify the crop on the held image before repeating.

```powershell
$folder = "captures/road01/broncofast8"
$test = "RayTracing/tools/kalm_stability.py"
python $test $folder cidlive cidslow cidv12 cidold cidrepeat --rect 1840 128 2096 232
python $test $folder cloudlive cloudslow cloudv12 cloudold cloudrepeat --rect 1320 360 1608 504
python $test $folder aerithlive aerithslow aerithv12 aerithold aerithrepeat --rect 1712 336 1968 496
```

| Hair sample | live | slow | v12 | old | repeat |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cid | 7.63 | 7.76 | 8.40 | 11.65 | 7.87 |
| Cloud | 8.84 | 8.77 | 10.05 | 43.87 | 12.67 |
| Aerith | 9.21 | 8.68 | 10.18 | 10.85 | 8.59 |

A switch back to fewer samples can look deceptively steady. For
instance in `broncovis8` Cid's hair at the same coordinates measured
87.10 at the start and 12.74 at the end with identical settings.
Prefer separate launches and compare moving footage as well.

| Add-on GPU ms | live | slow | v12 | old | repeat |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cid | 10.64 | 12.71 | 10.46 | 10.07 | 10.63 |
| Cloud | 15.71 | 22.35 | 14.93 | 13.32 | 15.67 |
| Aerith | 24.96 | 38.78 | 22.55 | 17.46 | 24.91 |

Use one-second timer reports in the final 3.2 s of each capture step,
excluding its first 0.6 s. These are small samples with recording
overhead. The eight extra checks in v12 cost about 0.4, 1.6 and 5.1 ms
in the three views. This is the setting selected for rc.9.

### Tiny Bronco in motion in 0.1.0-rc.9

In `broncomove9` record 36 consecutive native HDR10 presents from
the start of each close-up without stopping the clock. The median
change between frames fell in all three samples relative to rc.8.
In Aerith's shot the 90th percentile rose from 68.1 to 78.3. The
hair moved farther in each frame, 14.3 pixels versus 11.1. Repeat
at a matched animation step before attributing changes to noise.

Load the same Chapter 12 opening in Full RT Performance, frame
generation off, with lighting status displayed. Keep 4K HDR, DLSS
Performance and RR preset F. Identify shot 13 by the first four
intervals of `check_cabin.FIRST_SHOT`. From there advance the game
by 1/40 s per frame. In `broncofixed8a` and `broncofixed9` arm
the capture the shot before each close-up. Use `cuts=48` for 48
consecutive presents at native size, with the following rectangles.
The second box is relative to the capture. All right and bottom
edges are exclusive. The intervals start at frame zero of the cut.

| Cut | Capture | Hair | Frames inclusive |
| --- | --- | --- | --- |
| 15, Cid | 1088 0 2560 704 | 520 32 760 120 | 16–31 |
| 17, Cloud | 960 0 2528 1104 | 400 320 576 672 | 9–35 |
| 25, Aerith | 1056 0 2896 1472 | 1480 396 1624 900 | 9–23 |

Use PQ luminance × 10,000. For motion tracking, include 112 pixels
of padding where available, blur with σ = 2 pixels and multiply by
0.06 before clipping to 8-bit. Track a grid at 36-pixel intervals by
pyramidal Lucas–Kanade with 81-pixel windows and max level 3. Start
28 pixels above and to the left of the box, clamped to a two-pixel
inset. Fit a similarity transform by RANSAC with a 2.5-pixel tolerance.
Bilinearly align the next frame to the first of each pair, using the
original PQ values. Take differences of corresponding 8 × 8 means
and subtract the median difference. Measure median and 90th percentile
absolute differences for each pair. Report the median across pairs.

| Shot | Pairs | Median rc.8 → rc.9 | 90th percentile rc.8 → rc.9 | Motion in pixels rc.8 → rc.9 |
| --- | ---: | ---: | ---: | ---: |
| Cid | 15 | 27.67 → 21.87 | 79.59 → 58.25 | 5.70 → 5.70 |
| Cloud | 26 | 24.33 → 19.03 | 68.59 → 51.49 | 2.12 → 2.10 |
| Aerith | 14 | 19.64 → 18.23 | 66.09 → 63.31 | 7.38 → 7.34 |

The first rc.8 run stopped after Cloud. The check read the camera
after a delay while polling. Check the cut count at the log entry
for the completed step, plus the per-frame cut indices in the
recording. The two complete shots in that run gave 27.32 and 25.63.
The matched runs had 100 frames in Cid's shot and 80 in Cloud's.
The clock was restored after recording Aerith, before her shot ended.

Local changes fell 21%, 22% and 7% on these samples. They include
deforming strands, alignment error and changing light as well as
noise. Aerith is the least certain comparison, with as few as 70%
of tracking points fitting the transform on a pair. Keep inspecting
the rest of her turn and the low frame rate in this shot.

### Hair in the packaged build

Repeat the [held poses](#testing-the-cabin-visibility-estimate) in
`broncoheld9` with the packaged binary, without changing modes.
Compare the first 104 measured frames, after 104 settling frames,
against the first four-ray step of the separate `broncovis8` launch.
Use the three boxes above. This avoids carrying the higher sample
count's history into the controls.

| Hair | Four rays | rc.9 | Mean nits, control → rc.9 |
| --- | ---: | ---: | ---: |
| Cid | 87.10 | 8.68 | 5.76 → 5.75 |
| Cloud | 44.08 | 23.64 | 22.40 → 22.89 |
| Aerith | 21.51 | 8.93 | 13.02 → 12.53 |

The held samples show much larger gains than the moving comparison.
Cloud retained noticeable variation. The capture starts and exact poses
can differ slightly between launches. These results cover Full RT
Performance with the clock held. Do not extend them to all characters
or to the directional estimate in Quality.

### Chapter 12 timings in 0.1.0-rc.9

The private archive `8f216a41a5b7065f` passed extraction, load and
restart checks. The add-on `cf1b1f08d33bb319` matched the held and
moving captures and both unfilmed flights. All 25 GPU validation
cases passed and the normalized reports matched rc.8. All ten
analysis suites passed.

Use the [same timing interval and settings](#chapter-12-flight-with-the-revised-sampler)
for all three launches. Record one-second counts for the four seconds
starting at 85, 86, 87 and 88, during Aerith's close-up.

| Run | Presents | FPS | Slowest 1% FPS | Mean GPU busy | Close-up presents | Intervals over 50 ms |
| --- | ---: | ---: | ---: | ---: | --- | ---: |
| rc.8 | 6,972 | 48.75 | 23.69 | 20.32 ms | 32, 29, 30, 29 | 12 |
| rc.9 first | 6,888 | 48.17 | 20.38 | 20.55 ms | 27, 26, 26, 26 | 16 |
| rc.9 repeat | 6,887 | 48.16 | 21.61 | 20.56 ms | 27, 27, 26, 27 | 10 |

Both runs missed the 55 FPS goal. The close-up slowdown repeated.
Seven one-second intervals fell below 30 presents in the first rc.9
run and six in the repeat. The first run also had a 160.39 ms present
interval at 101.68 s over the river. PresentMon recorded 170.56 ms
GPU busy two rows earlier and 160.14 ms CPU busy on the long interval.
The corresponding timer window reported camera openness 1.00 and
mean add-on GPU time 5.50 ms. The repeat peaked at 18.27 ms in
seconds 100–103, but had a 119.62 ms interval at 92.15 s. These
window averages cannot attribute either individual hitch to a pass.
Keep them in the timing results.

### Guided visibility on hair

The working build after rc.9 uses the idea behind [Adaptive Environment
Sampling on CPU and GPU](https://cgg.mff.cuni.cz/~jaroslav/papers/2018-adaptiveibl/).
The camera observes which directions are open. Each pixel traces its own
fresh directions against the current scene. Only a mask of possible
directions survives to the next frame. A shot change clears it.

In Full RT Performance, in the same enclosed views as rc.9, the first
four rays still evaluate nearby lighting. Their open directions mark
cells in a grid of 32 azimuths by 16 heights per 64 × 64 render pixels.
The following frame samples four more directions from occupied cells,
one per stratum in the list. Missing coverage, including the first frame
of a cut, gets the previous eight ordinary extra checks when the list is
empty. The two masks and four cumulative counts per screen tile cost
576 KiB for a 4096 × 4096 view. Pixels outside the map keep the fallback.
Quality retains its existing directional estimate.

Let p be the original cosine density after folding directions out of
the head. It includes both the direction and its reflection in the
geometric plane. Let q be the uniform density over the occupied cells,
zero elsewhere. Each open sample from either distribution contributes
p / (4p + 4q) to the visibility of the fixed probe. A guided direction
below the geometric surface contributes zero. No change to probe
position, the near-light estimate or the missing-probe fallback.
The GPU check in `scenery_samples.hlsl` covers a guide missing half of
the lit directions, checking total energy, mean cosine and both sides
of the lit area. Run `fit_seen_test --part lighting --gbv`.

#### Direction and contribution checks

The held poses follow the [cabin diagnostic](#indirect-light-on-hair-inside-the-tiny-bronco).
In `broncodirs9`, read the first four ray directions, open bits, shading
and geometric normals, depth and distant luminance for 104 frames per
character. For Cid, Cloud and Aerith, 99.2%, 99.0% and 99.7% of the
next frame's open directions fell in occupied cells when weighted by
squared incident light. This tests prediction in held views only.

In `broncogrid9` compare four guided checks, eight ordinary checks,
two guided, six guided and four guided again in each held pose. Leave
90 frames to settle and read 104 frames at each setting. Restrict the
sample to hair pixels present throughout all five steps. Report the
root of the mean per-pixel temporal variance of the distant part of
diffuse light before RR, in scene units.

| Character | Pixels | Ordinary 8 | Guided 2 | Guided 4 | Guided 4 repeat | Guided 6 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cid | 4,932 | 711.77 | 504.57 | 384.41 | 390.49 | 325.50 |
| Cloud | 6,421 | 1,140.75 | 1,012.50 | 764.17 | 771.70 | 641.53 |
| Aerith | 4,459 | 1,132.06 | 989.38 | 742.51 | 735.08 | 606.72 |

The mean estimated visibility with eight ordinary checks was 1.87%,
3.97% and 6.64%. With four guided checks it was 1.87%, 3.99% and
6.64%. Mean distant luminance varied between the two guided steps,
with the largest difference from the control on Cloud (840.23 versus
822.37). After differencing the two 52-frame halves of each guided
step, the absolute correlations at offsets one and two across pixels
and frames were below 0.007. These are limited checks for a repeated
pattern. The final image includes the other lighting and reconstruction.

#### Moving comparison with rc.9

The clean build `cf70feb46c103a20` in `broncofixedgrid9` follows the
[same animation steps and boxes](#tiny-bronco-in-motion-in-010-rc9)
as `broncofixed9`. Local differences are in PQ luminance × 10,000.

| Character | Pairs | Median rc.9 → guided | 90th percentile rc.9 → guided | Motion in pixels rc.9 → guided |
| --- | ---: | ---: | ---: | ---: |
| Cid | 15 | 21.87 → 19.20 | 58.25 → 50.55 | 5.70 → 5.64 |
| Cloud | 26 | 19.03 → 13.57 | 51.49 → 37.61 | 2.10 → 2.18 |
| Aerith | 14 | 18.23 → 17.23 | 63.31 → 56.82 | 7.34 → 7.43 |

Aerith still has substantial variation. Her hair deforms during the
turn. At worst only 74% of the tracked points agree with the fitted
motion. Changes in the moving comparison include real lighting and
alignment differences.

#### Same-pose checks after reconstruction

Compare the [rc.9 held boxes](#hair-in-the-packaged-build) with the
working build in `broncoheldgrid9`, using separate launches. Variation
fell from 8.68 to 5.36 on Cid and 23.64 to 6.47 on Cloud. On Aerith it
rose from 8.93 to 15.73. The hold time is relative to the camera cut,
so the exact pose and the reconstruction history can differ.

To remove the pose difference, hold each shot once in `broncocrossgrid9`.
Use the diagnostic build without changing lighting mode or RR preset.
Alternate guided checks and ordinary checks for five steps, starting
and ending with guided checks. Leave 128 settling frames and score 144
frames each time. Use the same boxes as above. The contribution
diagnostic further up samples different boxes, especially on Aerith.
Measure fine contrast as the mean absolute difference between the time
mean of PQ luminance and that image blurred with a 2-pixel Gaussian.
Use the median of each setting's steps.

| Hair | Guided variation, three steps | Ordinary variation, two steps | Variation change | Mean brightness change | Fine contrast change |
| --- | --- | --- | ---: | ---: | ---: |
| Cid | 6.50, 6.42, 6.20 | 9.43, 9.84 | −33.4% | +0.6% | −0.3% |
| Cloud | 7.86, 7.34, 7.66 | 10.67, 12.01 | −32.4% | −0.1% | −7.4% |
| Aerith | 9.20, 9.58, 9.45 | 9.35, 9.17 | +2.1% | +1.1% | +2.5% |

Cloud's strands look a little softer. The fine-contrast measure can
include residual noise. Aerith's results overlap. The large increase
in the separate launches did not recur at that size, and the held
comparison does not establish a benefit for her. Keep both cases
open alongside the performance checks.

There is a second qualification on `broncocrossgrid9`. Its private
switch shared bits 12–14 of `pt_debug` with the glossy reflection
history test. Hair itself carries a positive hit distance and bypasses
`ReflectHold`, but neighbouring surfaces could change in the same
comparison. The [underside tests](#ambient-occlusion-on-aeriths-hair)
keep that switch at zero except for a separate history check. The
clean launches and the moving comparison used no such override.

#### Timing and other locations

With the [rc.9 timing settings](#chapter-12-timings-in-010-rc9),
one unfilmed launch delivered 6,868 presents at 48.03 FPS, 21.00 FPS
for the slowest 1%, and 20.60 ms mean GPU busy. There were 13 present
intervals above 50 ms. During seconds 85 through 88 the game presented
30, 28, 25 and 26 frames. This is a spot check. The two rc.9 runs
averaged 48.17 and 48.16 FPS. The 55 FPS target remains open.

The camera openness reading stayed at 1.00 in the two other locations.
Both use the original rays without guidance. In `noisegrid9guide` repeat
the [Kalm view](#repeating-the-kalm-wall-test) in Full RT Performance.
The plaster grid measured 0.86% and 0.83% and local variation was 3.58
and 3.76. In `noisegridrc8` the three corresponding grid readings were
1.02%, 0.93% and 1.06%, with variation from 3.15 to 4.34. This comparison
can catch a return of the strong pattern. It cannot establish that the
hair change improved the wall.

In `noiseout9guide` hold the Grasslands meadow at heading −140.6° and
pitch −10.0°. After 104 settling frames, measure 104 consecutive frames
twice at (1936, 981) to (1976, 1037) in the sunlit hair. Local variation
was 1.88 in both samples and mean brightness was 188.39 and 188.52 nits.
This is a repeatability check on the working build.

All 25 GPU validation cases passed. Relative to the preceding rc.9
reports, the normalized output changed in one printed value in
`seen_player`. Skin at the edge of the head in the path-traced hair
test measured 0.487 versus 0.486. Keep the older repository baseline
separate from this comparison.

### Ambient occlusion on Aerith's hair

In Full RT Performance with GI and reflections running, `AoOn()` is
false. The AO timer still includes the work at the first reader.
Check the actual pass counts in the log. The game resolves its own
screen-space AO. Direct lighting can read it for micro-shadows, while
the traced diffuse term retains the material's painted occlusion.
Turning GI off would also change which AO pass runs.

In `broncoao9` hold the Chapter 12 Tiny Bronco shot 25 about 1.05 s
after the cut. Use 3840 × 2160 HDR10, DLSS Performance, RR preset F
and no frame generation. Keep the renderer running and hold the game
clock. Allow 120 frames to settle and measure 112 consecutive presents
per step. Score [local variation](#sampling-noise-in-kalm) after RR.
Lower is steadier. The six patches below were selected from the
calibration frame before scoring. Right and bottom edges are exclusive.

| Hair | Display rectangle | Normal | AO set to 1 | Normal again | Near light held | Far light held | Both held |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Upper | 1712,336–1968,496 | 8.92 | 7.94 | 8.17 | 3.21 | 7.77 | 0.90 |
| By the ear | 1472,836–1696,996 | 8.71 | 8.81 | 9.24 | 5.27 | 7.67 | 0.90 |
| Under the ribbon | 2280,860–2480,956 | 8.92 | 7.89 | 7.85 | 3.29 | 7.58 | 1.23 |
| Upper braid | 3096,888–3264,1000 | 9.04 | 8.63 | 8.58 | 4.45 | 5.81 | 0.76 |
| Lower braid | 3336,1352–3512,1472 | 29.62 | 29.65 | 27.48 | 5.22 | 20.15 | 0.90 |
| Hanging lock | 1616,1248–1808,1408 | 7.95 | 7.37 | 7.51 | 4.51 | 6.39 | 1.59 |

The private shader writes 1 into the resolved AO target only on hair
(model 7) before the first light reads it. In complete reporting
intervals inside that sample, 96 resolves had 96 passes and zero skips.
The neighbouring normal steps each had 72 resolves and zero passes.
For a separate check, set AO to 0 between two later normal samples.
The lower braid scored 8.57, 9.23 and 8.80. The normal readings drifted
substantially during this run. Compare adjacent controls.

For the holds, average four RGB values per internal hair pixel during
the initial calibration step. Split diffuse and reflected light just
before and after `FarLightOn`. Substitute the selected means where at
least 80 observations were available. The near term includes the
moving cabin out to 8 m and the lamps added in this pass. The far term
is light through openings from the probe. Holding both and then setting
AO to 1 moved the lower braid from 0.90 to 0.87. These substitutions
are for a frozen pose only. They do not predict the gain from any
particular change to sampling during play.

#### First hits under the braid

The near term includes much more than close occlusion. In a second
launch, `broncoaodepth9`, repeat the pose and record 96 frames after
112 settling frames per step. Keep the six display boxes. Also read
48 × 40 internal pixels from each, starting at (896,188), (764,438),
(1168,432), (1564,456), (1684,688) and (828,644) respectively. The
private capture packs the six 256 × 160 display patches in two rows
of three, then the ray records on the right. Verify consecutive GPU
frame numbers. Keep pixels classified as hair with four full rays
throughout each step. Record each ray's first hit distance, material
and cache flags and returned luminance before the diagnostic changes.

Split the four full rays into hits within 30 cm and all others. This
distance is a diagnostic choice. The shader already passes through the
hair's own cards within 20 cm. Estimate each group's mean RGB per ray
at each pixel in the calibration step. When holding one group, multiply
its mean by the number of rays in that group **this frame**. Keep the
other group, the far probe and the lamps live. This preserves changes
in how many rays hit close geometry.

| Lower braid, in order | Local variation after RR |
| --- | ---: |
| Normal, hold ≤30 cm, hold other rays, normal | 30.26, 32.57, 4.88, 9.37 |
| AO set to 1, normal | 9.09, 7.17 |
| Hold residual after the four rays, hold both groups with live counts, hold entire near term | 10.06, 4.83, 4.68 |
| Normal, hold other rays, hold ≤30 cm, normal | 8.20, 4.78, 8.37, 8.92 |

Across five normal steps, 1,863 lower-braid pixels qualified in each.
The brightest 1% of their full rays carried 45.7–47.9% of the sum of
the rays' luminance, excluding the far probe. Those hits used the
moving geometry cache. The brightest 0.25% had a median distance of
about 55 cm. The records do not identify the asset unambiguously.

For each internal pixel subtract its time mean. Divide the sum of the
covariances of each distance group's contribution with the near term
by the sum of the near term's variances. The median shares over the
five steps were 0.57% within 30 cm, 85.01% from 30 cm to 1 m and 14.51%
past 1 m. These are separate medians of raw diffuse measurements.
They do not partition the noise on the displayed image.

In this held view the strongest lead is the sampling of bright
moving-surface returns. Test sampling those directions more often with
the appropriate weights. Keep the light they carry. The large fall in
the normal readings after the first hold is still unexplained. Check
fresh launches and the moving cut before drawing conclusions about
reconstruction history. This test leaves the material AO and the
shadows-and-AO lighting mode untested.

### Sampling bright hits on hair

In `broncolightdirs9` record the four ordinary directions, their folded
cosine densities and the light each returned in 104 held frames. The
216 × 60 internal rectangles start at (888,85) on Cid, (654,184) on
Cloud and (1600,674) on Aerith's braid. Fit a distribution to the first
two rays of each frame and score on the **following** frame. A histogram
of summed luminance gave a smaller estimated second moment than uniform
cones around one, two or four of the brightest hits. Using two original
and two guided rays in 32 × 16 angular bins gave estimated second moment
ratios of 0.59, 0.44 and 0.49 relative to four original rays, respectively.
This prediction excludes stratification and reconstruction.

The working shader uses the [same screen tiles and angular
bins](#guided-visibility-on-hair) as the visibility checks. The extra
weights and partial sums cost 17.125 MiB for the full map. Each camera
cut clears both guides. Where either is empty, keep all four ordinary
full rays. Else keep the first two and use the other two to sample
the previous frame's returned light. Only ordinary rays update the
maps. Each full ray still looks up its own light and blockers. The
four additional checks through openings retain their separate guide.

For folded cosine density p, light proposal q and N aimed rays, multiply
each full ray by 4p / ((4 − N)p + Nq). Apply this factor both to the
near light and to the ray's contribution to the existing estimate of
probe visibility. A sampled direction outside the geometric hemisphere
contributes zero. The limit on the integer recording each sample in the
map leaves room for 16,384 samples per tile. It never clips the light
used for shading.

The GPU test `fit_seen` integrates a folded cosine with a known guide.
One quarter of the proposal lies below the geometric hemisphere.
Check the rejection rate, total light, mean cosine and light on half
the hemisphere.

#### Comparing one and two guided rays

In `broncobounce9`, repeat the Tiny Bronco holds in Full RT Performance.
At each pose steer 0, 1, 2, 0, 2, 1 and 0 of the four full rays. Keep
normal reflection history throughout. Allow 120 frames to settle, then
score 112 frames at each step. Compare the median for each setting in
the [original boxes](#hair-in-the-packaged-build) and the [six Aerith
boxes](#ambient-occlusion-on-aeriths-hair). The final two columns compare
two guided rays against zero. Measure contrast on the time mean as in
the [earlier holds](#same-pose-checks-after-reconstruction).

| Area | Variation with 0 | With 1 | With 2 | Mean nits change | Fine contrast change |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cid | 6.06 | 5.42 | 5.72 | +1.3% | +0.1% |
| Cloud | 6.69 | 6.66 | 6.37 | +0.4% | −1.2% |
| Aerith, upper | 8.10 | 5.86 | 5.28 | +3.2% | −2.5% |
| By the ear | 8.96 | 6.94 | 6.39 | +1.7% | −2.6% |
| Under the ribbon | 8.10 | 5.23 | 4.51 | +3.1% | −1.3% |
| Upper braid | 6.20 | 5.39 | 5.05 | +0.8% | −1.2% |
| Lower braid | 8.06 | 6.31 | 6.09 | +1.2% | −0.4% |
| Hanging lock | 7.87 | 6.21 | 5.50 | +1.6% | −1.0% |

The three zero-ray controls on the lower braid measured 29.36,
7.07 and 8.06. The two-ray steps measured 6.34 and 5.84. As in the
AO test, the early control was unusually noisy. Using it alone would
overstate the improvement. Cid favoured one guided ray. The two-ray
setting gave the largest reduction on every Aerith patch and a small
change on Cloud.

#### Raw light and reconstructed brightness

In `broncobounceraw9` start the held Aerith comparison with **two**
guided rays. Alternate with zero for six steps. At each step settle for
112 frames and record 112. Use the [internal rectangles from the
distance test](#first-hits-under-the-braid), taking only hair pixels
with four full rays, a valid far lookup path and the expected number
of guided rays throughout all six steps. Measure the mean across all
pixels and frames per step. For variation, take the median over pixels
of each pixel's temporal standard deviation. Average each measure over
the three steps of each setting before calculating the percentage change.

| Area | Mean diffuse change | Near SD change | Far SD change | Total diffuse SD change |
| --- | ---: | ---: | ---: | ---: |
| Upper | +2.14% | −56.23% | −1.65% | −47.36% |
| By the ear | +1.29% | −52.33% | +0.96% | −34.85% |
| Under the ribbon | +2.25% | −58.02% | +2.85% | −46.88% |
| Upper braid | +0.28% | −25.18% | +1.89% | −10.60% |
| Lower braid | +0.54% | −45.46% | +0.25% | −20.54% |
| Hanging lock | +1.70% | −45.27% | +1.32% | −33.58% |

The change in variation is visible in the ray results before RR.
Brightness varies between steps. For example, the upper patch's mean
near light in sequence was 796, 713, 775, 752, 749 and 739. In the
144 × 120 display crop starting at (3336,1360), the lower braid's
reconstructed variation was 6.33, 8.40, 5.78, 8.71, 5.96 and 9.57.

To reduce the effect of changes between steps, repeat the hold in
`broncobouncepair9`. Split the pixels by a hash of their coordinates
and swap the assignments every frame. Both methods now see the same
moving geometry cache. Settle for 144 frames. Keep only pixels with
four full rays that alternate between zero and two guided rays on all
256 recorded frames. Compare each pixel to itself over the resulting
128 pairs. Score the raw inputs alone since the two methods share
reconstruction history.

| Area | Pixels | Mean diffuse change | Median diffuse SD change |
| --- | ---: | ---: | ---: |
| Upper | 969 | +0.71% | −49.2% |
| By the ear | 1,913 | +0.49% | −36.2% |
| Under the ribbon | 509 | +0.04% | −49.5% |
| Upper braid | 1,878 | +0.09% | −4.8% |
| Lower braid | 1,816 | −0.20% | −7.5% |
| Hanging lock | 1,790 | +0.12% | −40.7% |

The mean of the four full rays' sampling weights stayed within 0.08%
of one in every patch. The far term's median SD rose 2.7–7.5% here.
The near term's reduction more than offset that in total diffuse light.
These are measurements at a shared cache state. They cannot rule out
changes to the cache under sustained use or explain all the brightness
difference in the displayed image.

#### Bright hits in motion

Compare `broncofixedgrid9` with `broncofixedbounce9` in separate
launches with the same [40 Hz animation step and motion
measurement](#tiny-bronco-in-motion-in-010-rc9). Use the build without
diagnostic switches. The control already guides visibility through
openings. The candidate additionally aims two of the four full rays.
Report the median change after alignment and the median of each
pair's 90th percentile. Changes include motion and real lighting.

| Area | Pairs | Median change | 90th percentile | Median displacement in pixels |
| --- | ---: | ---: | ---: | ---: |
| Cid | 15 | 19.20 → 18.71 | 50.55 → 45.26 | 5.64 → 5.62 |
| Cloud | 26 | 13.57 → 12.15 | 37.61 → 34.23 | 2.18 → 2.09 |
| Aerith, front lock | 14 | 17.23 → 14.30 | 56.82 → 51.30 | 7.43 → 7.42 |

The median ratios of fine contrast in corresponding frames were 0.979,
0.998 and 1.011. For a separate look at the lower braid, expand the
Aerith recording to (1056,0)–(3840,1648) in both the candidate and a
repeat control, `broncofixedbraid9`. At (3328,1320)–(3456,1456) on
frames 41–47 it moves 21–24 pixels per frame. As few as 29% of tracked
points fit the transform. Motion blur and alignment error make this
comparison inconclusive. Keep it separate from the held braid result.

#### Flight timing with bright hits

Use the [same timing settings](#chapter-12-timings-in-010-rc9) with
recording off in both launches. Compare the visibility guide alone
with the build that also aims two full rays. The new run in
`captures/compare/road01-bounce9/rt_1` covers 6,865 presents in
the 143-second interval.

| Measure | Visibility only | Both guides |
| --- | ---: | ---: |
| Average FPS | 48.03 | 48.01 |
| Slowest 1%, FPS | 21.00 | 21.86 |
| Mean GPU busy, ms | 20.60 | 20.64 |
| Intervals above 50 ms | 13 | 11 |
| Mean frame interval in seconds 85–88, ms | 36.73 | 37.84 |

The four seconds covering Aerith's close-up had 28, 26, 26 and 26
presents with both guides. The full-flight mean barely moved, but
the close-up took 1.11 ms longer per frame in this comparison.
One run per build cannot establish a fixed cost. Keep the 55 FPS
target and close-up performance open.

All 25 GPU validation cases passed. Compared with the visibility-only
build, the normalized reports differed in one printed value in
`seen_player`. Skin at the edge of the head in the path tracing test
measured 0.486 versus 0.487, back at the rc.9 reading. Both the
visibility-only build and this build differ from the older saved
baseline in the same ten reports. The baseline remains unchanged.
