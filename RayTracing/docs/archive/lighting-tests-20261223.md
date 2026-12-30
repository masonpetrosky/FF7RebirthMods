# Lighting tests of December 2026, before the one look

These notes judge lighting that followed the game's bake at every pixel. On 2026-12-24 one look took its place
(`../recon.md`, "One look"). The methods that still hold are in `../lighting-tests.md`. The numbers here are the old
light's, and some test names and switches are gone.

All scene measurements here are local to a Steam build, one RTX 5070 Ti
and one 4K HDR display. Keep the recordings and game data private.
These are engineering trials during development. See [state](../state.md)
for the delivery build and remaining limits.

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

Use the capture controls in [settings](../settings.md) to isolate the
bake, local reflections and direct lights. A game-only control keeps
all three. The composite replay tests on real pixels that the game's own
irradiance goes through unchanged and that ours, with the add-on's marker,
takes the material's AO alone.

## Faces, hair and camera cuts

- **Cuts.** `tools/cut_film.py` films the thirteen face shots of the
  Chapter 12 cabin, each from its first frame. The game's own film is
  the control for level and grain. Compare the same millisecond after
  the cut, not the same frame number. Look at skin, brows, eyes and hair
  at full size: a sheet shrunk to fit hides single black pixels.
- **One face for as long as needed.** `cleared_ship.sav` opens in the
  main menu, a live close-up of Cloud in the scene's own light, and `e`
  steps through the party. `tools/drive.py open ... --save
  build/test_saves/cleared_ship.sav` holds it open, `film=` compares any
  number of settings on the same face, and `cut=N` simulates a cut.
  `--ini NpcMotion/RayReconstructionGuideKey=75` with `k*7` shows what
  Ray Reconstruction is given.
- **A step of a film is on its own.** The capture sequence counts frames
  and settling in presents, and each step starts from the session's
  settings with its own crop. Name the whole lighting in every step
  (`path_traced`, `gi`, `reflections`), or a step that names one
  toggle shows the session's mode with that toggle.

## Rooms and caves by day

- **Two saves for the two ways it can go wrong.** `ch3_mine.sav`: a cave whose gate lets in
  too much of the day, worst right after the load, while the scene is not whole. Film it
  before the camera moves, then after one turn round. `kalm_inn.sav`: a room whose windows
  let in too little. Look out of its windows first, or the street is missing its houses and
  the room is too bright. `tools/drive.py` has `face=HEADING` and `tilt=PITCH` for views that
  come back exactly.
- **Give it time.** The probes take 1,500 presents to settle after a switch of the mode. A change
  of `fill` or `bounced` alone is there at once.
- **Compare in nits, not on the picture.** Film `pt_debug` 201326592 (no light), 167772160 (an
  even 300 nits), 184549376 (the bake), then the light in question. In a box on a surface the
  light is 300 x (picture - none) / (even - none). Haze, dirty panes and the surface's own
  colour drop out.
- **Offline** `fit_seen` makes the places by hand. `bake_light` holds the rule for the day at
  each of them, `probe_memory` how fast the probes forget and that a held cave stays held,
  `light_shape` the sheen against brute force, `shown_light` the artists' third under ours,
  `player_lighting` both modes whole. `bake_grid` holds our reading of the game's bake
  against SampleGI's own output.

## What the measurements changed

- In the mine the lit ground could be more than a stop too bright.
  A sky fit on an opening can leave a full sun feeding ray hits deep
  inside. Bound the lighting of those hits with the room's bright
  baked samples as well as fitting an outdoor sky. The direct sun
  is still the game's light. Recheck crossings in both directions.
- At the mine carts, the selected tiles had a median of 0.495 nits
  in the control, 0.502 with all four RT effects and 0.495 with PT.
  On wet rock, 12,054 tiles kept their pattern. Their median changes
  were −0.018 stop in RT and −0.032 in PT. The middle 90% spanned
  −0.141 to +0.124 and −0.162 to +0.082 stop respectively. Turning
  on GI does not make the entire cave bright.
- A shorter AO offset keeps contact with the ground. At the 90 cm
  radius check boots and the bookcase, as well as the floor between
  them. The offline check also measures against 1,024 rays per pixel
  with a 500 cm radius. AO's origin bias is independent of the
  tolerance for GI and long shadows.
- In the ship hall, measure the same woven detail at (410,1480) to
  (1162,1960). Keep pixels that agree to 0.10 stop across the
  controls. The median over 12,489 highlights above 26 nits was
  35.2 nits. The carpet below 8 nits measured 5.48. The initial
  traced lobes left only 15.5 nits in RT and 14.6 in PT. The room's
  soft lights don't all have emissive meshes. Keeping more of the
  broad local reflection brought the highlights to 29.4 and 28.3,
  with pattern contrast of 5.5 and 6.5 against the control's 6.4.
  For the metallic border, in (2180,1288) to (2656,2020), the same
  material went through a moving-prop path when run separately and
  a scenery path with joint tracing. The 55,689 stable highlights
  above 34 nits dropped from 64.3 in the game to 24.6 in joint RT.
  Using the same material response for both queues gives 57.3 with
  reflections alone, 57.2 together, 57.5 separately and 56.6 in PT.
  At the doorway's brass rim, (1644,364) to (1744,674), highlights
  above 9 nits went from 6.1 to 13.0 in RT and 6.2 to 13.3 in PT.
  The control was 15.3. The GPU tests cover the full roughness
  range, sky weight and constant radiance.
- In the river's forward view the sunlit cliff went from 51 to 58
  nits under traced shadows alone. GI alone left it at 51. The
  shaded rock stayed at 2.8–3.1 nits across both modes. On turning
  left the shaded cliff was 4.76 in the game, 4.57 in RT and 4.59
  in PT. Its reflection measured 14.49, 14.03 and 13.83. The last
  game control was 13.85. Use a surface crop too, since a median
  can conceal lost detail on the water.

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

## River in motion

Turn left from the Chapter 12 river save. In the 4K crop (3342,943)
to (3693,1138), the small outcrop is visible in the water. The
original ray result lost its silhouette. At each ray hit, project
the 3D intersection back through the View. Reuse light from the
water shader's own scene copy only on a depth match. Fade the
weight toward the edge. On misses keep the original confidence as
well as the colour. Use `bake_test=16384` to see accepted hits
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
as in [the capture instructions](../../../tools/README.md). On compact
recordings, use `--compare GAME_FOLDER --match` to match each of 38 non-distant patches by normalized
correlation over log2 luminance with a 0.35 nit offset. Search within
0.14 s and 16 pixels of the control patch at 960×540. Keep correlation
above 0.86, penalizing a second of displacement by 0.09 when selecting
the closest match. These are per-patch median brightness ratios
(traced over game) during development. Poses and eye direction vary.

| Mode | Matched | 10th percentile | Median | 90th percentile |
|---|---:|---:|---:|---:|
| RT Performance | 32 | 0.838 | 0.919 | 1.016 |
| RT Quality | 35 | 0.875 | 0.934 | 1.024 |
| PT Performance | 34 | 0.856 | 0.910 | 1.020 |
| PT Quality | 32 | 0.875 | 0.941 | 1.024 |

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
Kalm, the ship, the mine carts and bridge, the river and Costa del
Sol each have 2,073,600 pixels. With the game's own irradiance the
patched composite gives the original output at every pixel. With ours
(marker 2) it takes the irradiance times the material's own AO, and the
rest of the shader stays as it is. This checks placement and
arithmetic. The live tests above are needed to judge the choice of light.

## Isolating the loss of skin detail

Use a fresh control and five runs of the same Chapter 12 flight.
Pass `--compact --replay pt` to `tools/cabin_sweep.py` on the variants.
Change one input to the composite at a time with `--bake-test`.
The character still gets the same ray budget. The table records
the median ratio across matched skin patches and the tattoo contrast
in cut 16. The P90 column is the median across that shot of the
brighter end of the tattoo in nits.

| Lighting before the skin change | Matched patches | Ratio | Contrast | P90 |
|---|---:|---:|---:|---:|
| Original lighting | — | 1 | 3.920 | 6.439 |
| Original diffuse, 1 | 33 | 1.008 | 3.862 | 6.519 |
| Original reflections, 2 | 34 | 0.910 | 3.713 | 5.546 |
| Both, 3 | 34 | 0.996 | 3.947 | 6.549 |
| Original direct lights, 128 | 37 | 0.932 | 3.611 | 5.430 |
| All PT, 0 | 33 | 0.924 | 3.597 | 5.470 |

Restoring diffuse light recovered the bright side of the pattern.
The other two changes in isolation left it dark. The skin models
therefore get 40% of the usual change to indirect diffuse light.
The material check runs on the game's own shading model at each pixel.
Eyes keep their higher sampling rate and the ordinary light response.

Repeat the same control comparison with both presets of each mode.
The table adds the 10th and 90th percentiles across matched skin
patches. A median near 1 does not guarantee the same brightness
at every angle. The moving highlight at the temple can gain about
a quarter in individual samples.

| Mode after the change | Matched | Low | Median | High | Tattoo contrast | Tattoo P90, nits |
|---|---:|---:|---:|---:|---:|---:|
| RT Performance | 35 | 0.864 | 0.961 | 1.071 | 3.653 | 6.034 |
| RT Quality | 34 | 0.894 | 0.966 | 1.112 | 3.678 | 6.095 |
| PT Performance | 33 | 0.923 | 0.970 | 1.043 | 3.749 | 6.119 |
| PT Quality | 33 | 0.941 | 0.981 | 1.066 | 3.756 | 6.117 |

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

## Diffuse brightness before compositing

The `player` replay test reads the native SampleGI bake at each shaded
pixel. It runs RT with GI and reflections, then PT, each at both presets.
Each ten-frame sequence covers two cut frames and eight settled frames.
It checks the actual diffuse result before material shading, including
the narrower bounds for skin models 3 and 5. These replays use static
lamps. Test the angular lamp data separately with `direct_light`.

Of 246,786,480 active samples across the three captures, none were
skipped, invalid or outside their allowed range. The table gives the
ratio of total diffuse brightness to the bake. No active sample in
these captures started black. The separate synthetic test includes
black in 8,192 cases across 16 exposures.

| Capture | RT Performance | RT Quality | PT Performance | PT Quality |
| --- | ---: | ---: | ---: | ---: |
| Kalm inn | 1.0018 | 1.0160 | 1.0290 | 1.0209 |
| Ship | 0.9357 | 0.9419 | 0.9305 | 0.9165 |
| Ship skin only | 1.0138 | 1.0232 | 1.0320 | 1.0318 |
| Costa del Sol street | 0.9979 | 1.0021 | 1.0000 | 1.0002 |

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

The suite runs the CPU recognizers and lamp replay first. The rest
run serially with GPU validation. The two `direct_hlsl` cases write
new lamp and sun planes with the captured lamp textures, then check
them against the NumPy implementation. The six `ambient` cases test
native diffuse and specular composition. `player` checks input coverage
and diffuse bounds on the selected character and scenery kernels.
These cases supplement the original offline suite. They cannot recover
the exact frames that were lost on December 14.

For kernel timings only, add `--player-profile` to the capture set
command. It runs only the three `player` scenes, using the same materials
and geometry without GPU validation. The timestamps separate the cache
update, base sampling, and character and glossy work.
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
but look much worse in a large patch of the picture. For these three
static views, flag a ratio above 1.15 at either scale. Real moving
cameras need a separate comparison after reconstruction.

## Contact under a room reflection

In the Kalm inn, compare the table legs and luggage on the floor.
GI alone kept the contact shadows. Enabling reflections weakened
them even with the game's diffuse light forced on. The composite
had removed screen-space occlusion from a traced ray, the retained
room reflection and AmbiguousLightA together. Only the ray already
tested visibility. Apply the game's full occlusion to the latter
two terms and add the ray with the material cavity response.

In `composite_test`, compare a zero ray and 100% room
reflection against native SSR with alpha zero. Allow a single half
step for the game's log and exp round trip. Before this change
8,909,810 texels across the six views exceeded tolerance. Afterwards
none of 12,441,600 did. The same tests check original SSR, modified
and unmodified diffuse light, and mixtures of ray and capture light.

A second loss remained under the bag. The floor there has roughness
around 0.55. Even a weak ray had replaced the game's entire screen-space
reflection (SSR) with a mix of that ray and the room capture. In the
original frame the median SSR weight in the first strip below the right
end of the bag was 1, falling to 0 away from the bag.

Keep the native SSR on broad dielectric surfaces at roughness 0.50 or
above. Between 0.36 and 0.50, select the complete result per pixel
with complementary probabilities across successive frames. The test
uses a strip at 140/255 for native SSR, a strip at 110/255 for that
transition and another at 18/255 for polished surfaces. In 864 static
and moving DXR frames the native strip remained bit-exact, including
under combined lighting. `bake_test=32768` keeps the earlier selection.

For the live test, measure the median luminance in a 12-pixel-high
strip on the floor. Divide by the median from a strip 42 pixels below
it. Three 4K HDR frames per setting. Ratios nearer one mean a weaker
shadow. Columns use x ranges 2822–2846, 3068–3154 and 3499–3559, starting
at y 1479, 1488 and 1497 respectively.

| Kalm lighting | Table leg | Left strap | Right end |
| --- | ---: | ---: | ---: |
| Game A | 0.697 | 0.504 | 0.423 |
| Game B | 0.692 | 0.503 | 0.422 |
| PT before both changes | 0.830 | 0.783 | 0.776 |
| PT after restoring room occlusion | 0.763 | 0.683 | 0.620 |
| Reflections alone, room occlusion only | 0.803 | 0.731 | 0.667 |
| Reflections alone, both changes | 0.698 | 0.506 | 0.422 |
| RT Performance | 0.618 | 0.395 | 0.334 |
| RT Quality | 0.616 | 0.386 | 0.323 |
| PT Performance | 0.667 | 0.463 | 0.395 |
| PT Quality | 0.651 | 0.452 | 0.393 |

## Direction sampling on scenery

After retaining the game's full result on broad reflections, a rough
surface could still sample the glossy lobe for its diffuse estimate
even when no reflection ray would reach the picture. Use
`TracedReflection` at the initial classification and again at resolve.
On those pixels use the cosine sample for diffuse light.

For two or four diffuse samples, neighbouring pixels visit the same
region of the hemisphere together. At four samples each pixel visits
all four cells of a 2 by 2 split in azimuth and squared radius, with
individually shuffled subcells and continuous jitter. Each coordinate
also visits each quarter once. Choose the single ray used to estimate
the indirect floor independently per pixel. Sharing the radial order
among pixels can save more time, but in the street test it changed
the PT Quality 8 by 4 block ratio from 1.00 to 1.98 while leaving
single-pixel noise within 0.01 percentage point. Discard that version.

The table gives temporal standard deviation as a percentage of the
bake in static native replays before reconstruction. Each entry shows
the earlier classification and independent ray order, then the two
changes together. There is one sample for diffuse light on ordinary
scenery at Performance, so its change comes from classification.

| Scene | RT Performance | RT Quality | PT Performance | PT Quality |
| --- | ---: | ---: | ---: | ---: |
| Kalm | 10.05 → 8.98 | 8.08 → 7.22 | 13.94 → 12.21 | 9.81 → 8.50 |
| Ship | 8.57 → 7.52 | 6.45 → 5.54 | 12.08 → 10.26 | 6.95 → 5.18 |
| Street | 17.37 → 17.15 | 12.84 → 12.44 | 23.97 → 23.39 | 14.58 → 12.85 |

In all twelve cases the aggregate brightness change was less than 0.4
percentage points of the bake. These runs measure the inputs to RR.
The cuts, moving subjects and water checks use the displayed result.

On a second series of replays the path-traced indirect dispatches on
Quality took 5.28 → 4.69 ms (Kalm), 5.32 → 5.03 ms (ship) and
8.54 → 7.83 ms (street). RT Quality went from 4.50 to 4.34 ms on
average across the three captures. At Performance the average RT
difference was −0.04 ms and the PT difference +0.05 ms. Do not infer
a Performance speedup from this test.

## How GI and ambient occlusion interact

The RT Performance path used the same random direction for a pixel's
AO and diffuse GI when both sampled a cosine lobe. The single estimates
looked fine on their own. A ray that escapes contact darkening is also
likely to see more light. Multiplying the two estimates made some edges
too bright and increased grain.

Use a different seed for AO. For two rays, take opposite azimuths and
complementary squared radii. Both samples retain the cosine distribution.
Run `--player-noise` to dispatch the AO shader on the same geometry,
depth and frame index as the diffuse shader and check the correlation.
A pooled temporal correlation with magnitude 0.05 or higher fails the
check. In these three captures the maximum after the change was 0.0003.

| Scene | Earlier correlation, Performance | Mean bias removed, pp | Product σ, Performance | Product σ, Quality |
| --- | ---: | ---: | ---: | ---: |
| Kalm | 0.438 | 0.87 | 25.07 → 23.13 | 16.45 → 13.58 |
| Ship | 0.541 | 0.67 | 19.46 → 17.54 | 12.26 → 10.11 |
| Street | 0.133 | 0.41 | 25.10 → 24.06 | 17.19 → 15.33 |

This diagnostic multiplies the diffuse estimate relative to the bake
by visibility at the default 90 cm and 0.8 strength. It assumes full
material visibility and omits the game's AO response, albedo and
reconstruction. Bias is the average covariance in percentage points
of bake for Performance. Standard deviations are percentages of bake.
With AO alone, the ship's Quality deviation fell from 11.67% to 9.12%.
Performance still takes one sample and its deviation stayed at 16.51%.

### After reconstruction

Record the wood floor, wall and door on the right of the passenger ship
at 3840×2160. Keep the 1280×1152 crop at (2432, 640) at native
resolution. For each take record 96 consecutive frames in HDR10 after
163 frames of settling per mode. Compare identical steps in both takes
with `RayTracing/tools/lighting_compare.py BEFORE STEPS... --temporal-pair AFTER`.
Keep the game-only steps `game_a`, `game_b` and `game_end` in both folders.
A single set of 5,308 out of 5,760 patches matched all 24 steps.
In addition to the still-image checks, each control must have a temporal
standard deviation below 0.03 stops over each 16×16 patch.

Average in linear light, then take log2 with a 0.02 nit offset. For each
patch, measure variation over time on each 4×4 area and take the root
mean square of the 16 standard deviations. Also measure the root mean
square of successive changes in the 16×16 mean. These are the 90th
percentiles across patches in thousandths of a stop, before → after.

| Setting | 4×4 variation | 16×16 frame step |
| --- | ---: | ---: |
| Game A | 4.02 → 4.03 | 1.17 → 1.14 |
| Game B | 3.73 → 3.72 | 1.25 → 1.15 |
| GI and AO, Performance | 8.18 → 8.05 | 1.57 → 1.51 |
| GI and AO, Performance repeat | 7.82 → 7.63 | 1.55 → 1.51 |
| GI and AO, Quality | 7.35 → 6.50 | 1.41 → 1.32 |
| GI and AO, Quality repeat | 7.32 → 6.55 | 1.41 → 1.31 |
| All RT, Performance | 7.97 → 7.68 | 1.58 → 1.52 |
| All RT, Quality | 7.11 → 6.56 | 1.35 → 1.30 |
| Game end | 3.89 → 4.55 | 1.19 → 1.18 |

The Quality reduction in fine grain held up in both repeats. The last
game-only control varied more on the second run. A small difference
at Performance is inconclusive. These values describe a fixed view.
Use the river and cabin tests for camera or subject motion.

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
