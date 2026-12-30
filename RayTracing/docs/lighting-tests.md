# Lighting development tests

[Current status](state.md) · [Offline regression cases](../../docs/development.md#offline-lighting)

| Question | Evidence |
|---|---|
| What changes when the camera moves? | [Faces and cuts](#faces-hair-and-camera-cuts), [dense rooms](#dense-rooms-and-moving-cameras), [flight](#chapter-12-flight) |
| How do water contacts behave? | [River](#chapter-12-river-contacts-2026-12-30), [shoreline](#shoreline-fade-2026-12-29), [material reuse](#water-material-reuse-2026-12-29) |
| Which foliage casts shadows? | [Mask coverage](#environment-mask-coverage-2026-12-29), [palm motion](#costa-palms-in-wind-2026-12-29), [wind](#wind-and-the-traced-silhouette-2026-12-29) |
| How can I reproduce a result? | [Replay](#replaying-the-december-23-captures), [mode checks](#final-mode-checks), [RR recovery](#recovery-when-ray-reconstruction-stops) |

All scene measurements here are local to a Steam build, one RTX 5070 Ti
and one 4K HDR display. Keep the recordings and game data private.
These are engineering trials during development. See [state](state.md)
for the delivery build and remaining limits.

The [archive](archive/lighting-tests-20261223.md) holds the measurements of the light that
followed the bake, up to 2026-12-23.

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
the build does, with each hit's own rays on what moves, and with a ray
of each pixel's own on the scenery, and hold the build to both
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
python RayTracing/tools/rdc/check_wind_log.py captures/veg-verify/base/eid_12588 captures/veg-shared-refit/ReShade.log --refit --holds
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
