# Handoff

[Lighting roadmap for 0.1 and 1.0](RayTracing/docs/roadmap.md) · Vegetation is a release priority for 0.1.

Start with the [repository instructions](AGENTS.md), [lighting instructions](RayTracing/AGENTS.md) and [the look's rules](RayTracing/docs/look.md). See the [developer guide](docs/development.md) for verification and source ownership.

## Working tree after rc.9

**Tiny Bronco visual review is incomplete.** Follow the [motion review checklist](RayTracing/docs/roadmap.md#visual-review-in-motion)
before signing off on the cabin. The 67 s Full RT Performance preview in
`private/road01/bounce9/preview` had 13 overview frames and a 2.5 fps
pass at 57.95–62.35 s, plus selected 4K frames and an automated luma scan.
The comparisons in `private/road01/bounce9/review` show much less shadow
detail than the earlier `flight_original` recording in the rear seats
at 0:22, on Cid at 0:39 and on Barret at 0:53–0:58. The cause is open.
Check the cut to Aerith and her swinging braid at source cadence too.

[Sampling bright hits on hair](RayTracing/docs/lighting-tests.md#sampling-bright-hits-on-hair)
now aims two of the four full rays in enclosed Full RT Performance
views when both guides have data. In the Tiny Bronco, held variation
fell 24% on Aerith's lower braid and 44% under her ribbon against the
visibility-only build. In [moving shots](RayTracing/docs/lighting-tests.md#bright-hits-in-motion),
local change fell about 3%, 10% and 17% on Cid, Cloud and Aerith's
front lock. The swinging braid could not be tracked reliably. Check
the upper hair's small increase in brightness and loss of fine contrast.
The flight averaged 48.01 FPS. Aerith's close-up still fell to 26.
The working build and local tests are in `private/road01/bounce9`.
The installed add-on and private rc.9 archive are unchanged.

### Earlier visibility work

[Guided hair visibility](RayTracing/docs/lighting-tests.md#guided-visibility-on-hair)
uses the previous frame's open directions to guide four fresh checks
in enclosed views. In the Tiny Bronco the median local change in motion
fell 12%, 29% and 6% on Cid, Cloud and Aerith relative to rc.9.
[Matched holds](RayTracing/docs/lighting-tests.md#same-pose-checks-after-reconstruction)
improved on Cid and Cloud, with a reflection history override in that
diagnostic. Check Cloud's softer contrast and Aerith's inconsistent
stationary results before promoting the build. One
unfilmed flight ran at 48.03 FPS with a low of 25 presents in one second
of Aerith's close-up. The 55 FPS target remains open. See
`private/road01/guide9` for the local build, diagnostics and results.
All 25 GPU checks passed. The private archive below still contains rc.9.

[Aerith's lower braid](RayTracing/docs/lighting-tests.md#ambient-occlusion-on-aeriths-hair)
still boiled with screen-space AO neutralized in Full RT Performance.
The brightest 1% of four-ray bounce samples carried 46–48% of their
light in five normal steps. The early and late RR output at a held
pose still differs. See `private/road01/ao9` for the two diagnostic
builds, ray analysis and repeat scripts. Neither build is for play.

## Private lighting candidate 0.1.0-rc.9

[Hair inside the Tiny Bronco](RayTracing/docs/lighting-tests.md#indirect-light-on-hair-inside-the-tiny-bronco)
now gets eight extra distant visibility checks in Performance when
moving surfaces block most of the daylight. The [moving comparison](RayTracing/docs/lighting-tests.md#tiny-bronco-in-motion-in-010-rc9)
showed 21%, 22% and 7% less local change for Cid, Cloud and Aerith.
The [unfilmed flights](RayTracing/docs/lighting-tests.md#chapter-12-timings-in-010-rc9)
averaged 48.17 and 48.16 FPS, falling to 26–27 on Aerith. The cost and
remaining motion on her hair are open. Quality still uses the
directional estimate. The archive is
`dist/FF7RebirthModsLighting-v0.1.0-rc.9.zip`. All 25 GPU validation
cases passed and their normalized reports matched rc.8. The archive
passed extraction, load and restart checks. See `private/road01/rc9`
for results and `private/road01/rc8` for the diagnostic scripts.
This is a private build. The [release checks](RayTracing/docs/roadmap.md)
remain open.

## Private lighting candidate 0.1.0-rc.8

[Kalm wall and hair](RayTracing/docs/lighting-tests.md#sampling-noise-in-kalm)
now have separate stationary image checks. Show lighting status gives
the active mode and preset during observation. Full RT Performance now
traces an independent ray per scenery pixel. Capture override `pairs=1`
keeps the old two-pixel comparison. The separate reflection estimate
on the first frame of a shot still evaluates nearby rays. The [daylight sampler](RayTracing/docs/lighting-tests.md#sampling-directions-to-bright-surfaces)
uses fresh directions and both banks of the previous-frame hints cost
2 MiB together. The grid is fainter but measurable. Check moving views
and [isolated ground dips](RayTracing/docs/lighting-tests.md#gongaga-after-the-sampling-change).

The [repeat](RayTracing/docs/lighting-tests.md#validation-in-010-rc8)
in `captures/road01/noisegridrc8` showed 71% less grid contrast and
77% less local motion. The first comparison and hair tests are in
`captures/road01/noisegridday` and `captures/road01/noisestrand3`.
See [cold starts](RayTracing/docs/lighting-tests.md#the-first-two-frames-with-an-empty-cache)
for the extra bounce with an empty cache. The [daylight change](RayTracing/docs/lighting-tests.md#daylight-after-a-cut-in-kalm)
covers nearby walls after a cut. The mean now passes in Kalm but
individual first frames still vary. Logs are in `private/road01/rc8`.
The tested binary is in `dist/FF7RebirthModsLighting-v0.1.0-rc.8.zip`.
The archive passed extraction, load and restart checks. All 25 GPU
validation cases and 11 targeted replays passed.
The package remains private. Finish the [candidate checks](RayTracing/docs/roadmap.md)
before a public preview.

## 0.0.16 Performance and local release checks

The [27 flights](RayTracing/docs/lighting-tests.md#flight-timings-for-0016)
used the extracted local 0.1.0-rc.3 add-on. PT Performance averaged
49.8 FPS in flight and 36.1 in the meadow. Quality modes with traced
indirect light repeatedly dropped below 30 in the cabin. A 334 ms PT
hitch in the first flight needs a full GPU trace. The first
[F2 and compatibility checks](RayTracing/docs/lighting-tests.md#first-gameplay-and-f2-checks)
passed with the updated and stock runtimes. The working preview
also [guards repeated frame generation warnings](NpcMotion/docs/dlss-models.md)
against changes in the requested configuration.

All 25 GPU validation cases passed. The nine normalized reports that
differ from the checked-in baseline all match the previous water run.
All 25 match between those two local runs. Keep the notes on the
[rail behind Rufus](RayTracing/docs/lighting-tests.md#the-rail-with-the-camera-held-still)
separate from the test of grain over the window.

Local files include `private/road01` for test records, `captures/compare/road01-rc3`
for unfilmed flights and `dist/FF7RebirthModsLighting-v0.0.16-performance-preview-local.zip`
for the private package. Install checks use the [offline release script](tools/lighting_release.ps1).
The working candidate is untagged and unpublished. Recheck the measurements
against the final payload. See the [remaining release checks](RayTracing/docs/roadmap.md).

## 0.0.15 Water and reflections

[The water material clock](RayTracing/docs/lighting-tests.md#water-material-lifetime-in-0015)
now advances once per rendered frame. Repeated water draws were
expiring material early. The Chapter 12 river turn retained more
off-screen detail. The live brightness measurements overlap.
Keep the paused-learning run as a stress test.

[Costa del Sol](RayTracing/docs/lighting-tests.md#costa-shallows-in-0015)
confirmed the 16 cm fade at the sand. Over Barret's submerged
legs the rays hit dim off-screen scenery. The rays over Cloud's
legs missed. Compare the lighting on the distant hits with the
environment before changing that contrast. Long crossings, steep
banks and foreground occlusion remain open.

The private comparison is `private/water15/Water-review.html`.
Use `build/test_saves/ch7_costa_shallows.sav` for the beach.
The local preview is
`dist/FF7RebirthModsLighting-v0.0.15-water-preview-local.zip`.
All 25 GPU validation tests passed. Only the expanded water test
changed its normalized output from the previous preview.

## 0.0.14 Light at the collar and in the Tiny Bronco

[Short rays at the collar](RayTracing/docs/lighting-tests.md#short-rays-at-the-collar)
traced a sharp dip under Cloud's chin to the reuse of nearby
bounced light on people. Allow cells down to 2 cm there. In the
32 × 32 patch the share of freshly traced light rose from 40.5%
to 72.8% in PT. The first few frames can still darken. Record
the wall and the collar separately.

The local preview is
`dist/FF7RebirthModsLighting-v0.0.14-collar-preview-local.zip`.
For the full-frame comparison, the smaller PT repeat and
the cabin masks see `private/neck14/Collar-and-roof.html` and
the README beside it. The GPU tests passed and the baseline
differences matched the previous preview.

Keep the [Kalm highlight](RayTracing/docs/lighting-tests.md#width-of-the-kalm-highlight)
at its original width. Spreading it brightened frame five.
At the [cabin roof](RayTracing/docs/lighting-tests.md#cabin-roof-and-portholes)
the longer shadow check also caught rays through a porthole
onto the pilot's seat. The rear pipe is still open. Use the
seat as a control when testing a way to distinguish the roof
from the glass.

## 0.0.14 Kalm at DLSS Quality

[The input resolution comparison](RayTracing/docs/lighting-tests.md#input-resolution-at-the-kalm-window)
matched six frames per mode at both Performance and Quality.
The narrow strip improved at Quality, but the larger sill still
started dim at every starting offset in the RR replay.

[The Quality glare correction](RayTracing/docs/lighting-tests.md#glare-at-4k-dlss-quality)
handles the 1280 × 720 to 1920 × 1080 expansion at 4K. The old
twofold check skipped every draw at this setting. In the wall,
bench and floor regions of shot five the count of severe drops
on the first transition went from 82 to zero in PT and from
121 to zero in RT. The sill still started 8.4% dimmer in PT
and 6.7% dimmer in RT. Other ratios still use the game's draw.

Across the whole first transition of shot five, the severe
pixel count went from 532 to 14 in PT and 437 to 2 in RT.
Shot four needs a separate check near the collar. The sharpest
dip occurred once. A smaller one was already present in the
input to RR. The local preview is
`dist/FF7RebirthModsLighting-v0.0.14-quality-preview-local.zip`.

The local notes in `private/quality14/README.md` describe the
captures, viewer and replay. Following the sill with the recorded
depth and camera matrices still gave a 9–14% first-frame deficit
at the RR output. The [width comparison](RayTracing/docs/lighting-tests.md#width-of-the-kalm-highlight)
followed this check.

## 0.0.14 Kalm window and sun disc

[The matched replays](RayTracing/docs/lighting-tests.md#brightness-after-the-cut-to-the-kalm-window)
reproduced every RR output pixel in three six-frame sequences.
Direct sun supplied about 98% of the light entering RR at the
sill. With that sun alone the first output was 16.9% dimmer
than frame five. At the post and curtain, check the sparse
sunlit hits of the bounced light. Neither got direct sunlight.
Keep the normal reset, motion vectors and guides. More resets
made other areas worse.

[Four-ray sun sampling](RayTracing/docs/lighting-tests.md#sampling-the-sun-disc-at-a-cut)
now covers the whole disc on newly seen scenery. Its shadow
edges tested closer to the 128-ray reference. It changed very
little at this sill. See the input resolution comparison above.

[The delayed chair shadow](RayTracing/docs/lighting-tests.md#chair-shadow-after-the-kalm-cut)
was a different fault. The chair was visible but absent from
the first two traced scenes. A cut can now use up to 96 builds
for new shapes within the existing triangle budget, then the
ordinary 64 again. An explicit limit still applies throughout.
On separate full 4K RT and PT films the shadow was present
from the first frame and no floor pixels dropped over 0.05 PQ
across the first four transitions of shot five. Brightening at
the sill remains. Time the extra work on unfilmed cuts before
drawing any performance conclusion. A second PT launch with
the 96-build ceiling confirmed the chair shadow. A spike on
the left in shot three appeared in the first PT run only.

Local replay and both frame viewers in `private/settle14/README.md`.
The local preview is `dist/FF7RebirthModsLighting-v0.0.14-window-preview-local.zip`.

## 0.0.14 Kalm glare test

[The live shader trace and measurements](RayTracing/docs/lighting-tests.md#using-reconstructed-light-for-glare)
show that `AntiFlickerPS` feeds unreconstructed scene colour into
glare at a cut. The twofold glare expansion now uses the picture
after Ray Reconstruction and motion blur. The game keeps its own
glare history, reduction and composition. The 3:2 case is covered above.

In the Chapter 2 opening at 4K DLSS Performance the first frame
lost 406 severe pixels across the wall and left regions in PT
and RT with the previous preview, two with the new one. The floor
went from 97 to zero. The lamp and window kept their glow during
a turn. Relative to frame five, the sill still started 9–12%
dimmer. The window replay above separates this shift from
isolated pixels and checks actual hit and sunlight masks at
the wall. Other resolutions still need live checks.

Local files are `private/rr14/Kalm-before-after.html` and
`private/rr14/README.md`. Compare the cells preview with
`0.0.14-glare-preview-local`. The original checkerboard test is
in `private/rr14/Kalm-glare.html`. It used texture copies.
The earlier bulk clear crashed in the driver.

## 0.0.14 first sunlight in Kalm

[Four matched launches](RayTracing/docs/lighting-tests.md#averaging-the-first-material-samples-in-kalm)
show less drift on the post. At a cut, average all the valid
samples for each untiled material before GI. Give a new cache
cell the mean sunlight its first hits already traced. The first
update used to give the entire cell one point's shadow test.
No change to the player's settings.

The absolute difference between frames one and five averaged
9.5% on the post, down from 26.7%, and 3.4% on the floor, down
from 5.7%. The RT repeat got worse. All four runs missed 5%
somewhere in the first five frames. The wall drift rose from
6.3% to 11.0%. More severe pixels disappeared around the curtain.
Keep the previous preview as the control.

On the PT post, frame three dipped 10.9% below frame five even though the
first was within 3%. `chapter_tour.py specks --distinct --patches`
reports the worst excursion as well as the first. The private
viewer is `private/cells14/Kalm-light.html`. Recordings use
`m14-donept` and `m14-donert`, with `again` for the repeats.

The 25 GPU checks passed. All 25 normalized reports match the
previous run. The older stored baseline agrees with 18. All three
RenderDoc material replays passed with lower median error. On the
Kalm replay material sampling took 0.151 ms at a cut, up from
0.104 ms. Ordinary lighting passes were within timing noise.

Local `0.0.14-cells-preview-local` ZIP `4abaf35752a5d28f`,
add-on `cf7ca708e72b1b26`. The package check, lint and fast
checks passed. All four launches used that binary. The game
closed and the installation and saves were restored.

## 0.0.14 materials at a cut

[First light on the post in Kalm](RayTracing/docs/lighting-tests.md#first-light-on-the-post-in-kalm)
traces the flash to nearby surfaces still using grey for their
first bounce. In the traced 52.52-nit PT frame, two missing
material records accounted for 89% of the incoming diffuse
light on the post. The post's own colour and direct light held.
Learn visible environment colours at the cut, before GI,
using the game's base colour and metallic. Leave captured
tiles, character sections and the normal composite sampling
alone. The new pass takes a median 0.104 ms on the offline
Kalm scene at 1920 × 1080. It adds no dispatch between cuts.

Both full-frame trials removed the broad flash. The post
still started 19% above frame five in PT and 22% above it
in RT. On repeat the first frame exceeded the fifth by 54% in
PT and 12% in RT. The small dots remain. Use `chapter_tour.py specks`
with `--distinct --patches` to catch disappearing patches too
large to count as dots. Compare the floor, the post and the
wall separately. The private viewer is `private/post14/Kalm-post.html`.

The post had zero severe pixels in all four trials. The next
[cache tests](#0014-first-sunlight-in-kalm) check the first hit's
material and the transition to shared light.

All 25 GPU checks and the three RenderDoc material replays
passed with GPU validation. Eighteen results match the older
stored baseline and all 25 match the last full run after
normalization. The material tests now withhold all environment
colours for one frame before the existing 256-frame check.

Local `0.0.14-post-preview-local` ZIP `13c9384f142b26f5`,
add-on `09797bfec2cda68c`. The package check passed.
The game closed and the installation and saves were restored.
Keep the wall preview for comparison. For RT the matched
control is `l14-oldrt`, since `k14-dayrt` used a split.

## 0.0.14 wall tests

[Kalm daylight](RayTracing/docs/lighting-tests.md#daylight-on-the-wall-in-kalm)
matched 29 of 32 severe spots on the title wall to long rays going
through or near openings. Including back faces did not block them.
Sharing diffuse samples failed the divider check or failed to hold
up on repeat. Keep the reflection change below. In the new private
preview [two additional directions](RayTracing/docs/lighting-tests.md#sampling-daylight-through-openings)
test daylight beyond 12 m at the same pixel. Near light keeps
its weight. The extra rays run only at the cut on fully rough
scenery in the one-ray path with the eye raising the daylight.

In two PT comparisons swapping the squares, the severe pixel
count fell on the title wall (412 to 208) and floor (195 to 96).
The number of spots barely changed. The floor started 18–19%
brighter than the fifth picture. The scenery pass took 7.46 ms
at this cut against 4.91 in the control and 2.52 in both on the
next frame. Keep this as a comparison. The 0.5 ms target and
5% settling target remain open.

RT wall splits gave 218 severe pixels against 167, then 192
against 12. The 32-frame jamb check passed at 1.059×. Both
sides of the wall comparison still dimmed over those 32 frames.
The RT floor had 28 against 27 severe pixels in the one split
covering it.

The post left of the red curtain was the next lead at
(40, 320) to (92, 710). The strip fell from 39.23 nits to 12.85
in the first two frames. Both sides of both PT splits showed it.
The measurements above cover the material and direct light.
A rejected diffuse-sharing trial saved all
30 frames and hit the known shutdown fault at `exe+0xb5880c`.
The final sessions closed normally and restored the installation.

All 25 tests passed with GPU validation. Eighteen matched the
stored baseline. Compared with the previous complete GPU run
the only new output was the two extra measurements at the end
of `seen_player`. Running those earlier advanced probe state in
a later test. The final order preserves every existing measurement.
Fast checks passed including all nine analysis suites. The final
build and the package both match the tested add-on hash.

Local `0.0.14-wall-preview-local` ZIP `b90c1fcb39ad73be`,
add-on `6374fce2666d5122`. See `private/wall14/Kalm-wall.html`
and the capture index in the same folder. The previous package is
untouched.

## 0.0.14 cut tests

The [Kalm first-frame sampler](RayTracing/docs/lighting-tests.md#tracking-a-flash-to-a-ray-in-kalm)
uses rough reflection directions from compatible surfaces during the
first frame of a one-ray shot. The two PT comparisons recorded 105
severe pixels with the change and 321 without it. The area above
0.05 PQ fell 43%. Faint spots remain. The new squares were 2.7–5.0%
brighter at first. The wall by the title
has a separate concentration of bright points. Thirteen of 19 severe
spots there matched rays reaching sunlit scenery 29–73 m away.
Check visibility through the openings. In one RT split,
the floor gave 32 severe pixels against 175 and the first-frame
brightness difference was 7%. The 32-frame RT jamb check passed at
1.072×. The right panel still dimmed over the shot.

Two unsplit PT runs gave 144 and 151 severe pixels on the floor. The
first recorded all 36 frames then hit the [known shutdown fault](docs/one-addon.md)
at `exe+0xb58879`. Session recovery passed and the repeat closed
normally.

All 25 GPU cases passed with GPU validation. Eighteen reports matched
the stored baseline. Against the previous full run the only difference
was the new first-frame measurement in `seen_player`. Fast checks
and all nine analysis suites passed.

Local `0.0.14-cuts-preview-local` ZIP `3d5be25d54876026`,
add-on `18030e8952ead1d8`. See `private/cuts14/Kalm-0.0.14.html`
and the capture index in that folder. The split tests use this build
on both sides with direction sharing disabled on the control squares.

## Private lighting preview 0.0.14

The [mine shaft](RayTracing/docs/lighting-tests.md#light-from-the-mine-shaft)
let distant sunlit ground illuminate Barret's boots and a rock from
below. For a ray escaping below the horizon, check for opaque level
geometry overhead 24 m along the ray. Testing at 6 m misdirected
light coming through a real window in the synthetic room. PT and RT both lost the white
glow. The gate stayed bright through a turn in PT. This is one
visibility sample. Check complicated overhangs and the cost in open
country. The Tiny Bronco's roof gap is still open.

The [Chapter 2 test](RayTracing/docs/lighting-tests.md#the-first-distinct-image-at-the-inn)
can compare distinct images with `chapter_tour.py specks --distinct`.
On the initial 0.0.14 build, PT had 297 small spots at the first comparison,
the next 7, then none. A trial sharing rays
on rough surfaces produced a 16-pixel repeating pattern. Keep that
shader out of play. The first 6 m RT door test completed all 192 frames
then hit the [rig shutdown fault](docs/one-addon.md) at
`exe+0xb5880c`. The game closed and save recovery passed. The second
run passed the edge check and closed normally. In both films the panel
still dimmed over time.

[Three inn visits](RayTracing/docs/lighting-tests.md#returning-to-the-inn-door)
found dimmer door panels after a turn. The difference survived an
extra 880 renders. The final build had 30% and 35% less light on
the two panels. Repeat with the pose fixed. Use the session
checker's `--dry-start` for this route. The first water pipeline
appeared on turning toward the street.

All 25 GPU cases passed with GPU-based validation. Eighteen matched
the stored baseline. Relative to the previous full run, four printed
lines in `probe_memory` and `shot_lights` changed by at most 0.003
nits and `seen_player` gained the roof check. The existing baseline
was left in place. Fast checks and all nine analysis suites passed.

Local ZIP `e21fe38ff11cf43f`, add-on `d5c8af3b289ebcb3`.
See `private/v14/Interior-lighting-0.0.14.html` and the README there.
Of the `captures/i14-` recordings, only `shaft24`, `shaftRT24`,
`opening24`, `jamb24` and `revisit24` use the 24 m build. All five closed
normally. The earlier 6 m build failed the wide-window test and was
withdrawn.

## Private lighting preview 0.0.13

The [hair resolve](VegetationAndHairFix/docs/layered-hair.md#light-between-pixels-in-0013)
now follows a strand between pixels. This eliminated a jump in the
half-pixel GPU test. At Costa the held detail error fell 1.5% for Cloud
and 2.5% for the reader. Some takes showed slightly more flicker.
Keep motion, portrait details and highlights on the character list.

[Character lights](RayTracing/docs/lighting-tests.md#character-glow-in-gameplay)
now have an RGB regression check in `composite_test`. Red XIII's
secondary light reaches nearby surfaces. The strip on Barret's gun
is self-lit. The Corel test could not distinguish turquoise spill
from repeat variation. No lamp, brightness or opacity settings changed.

Local ZIP `9ae66e26d576e41a`, add-on `caf27ded8c021b43`.
See `private/v13/Character-lighting-0.0.13.html` and the README there.
`captures/h13-lab` and `h13-corel` used trial shaders in 0.0.12.
`h13-seaside` used 0.0.13 with temporary shader swaps and disabled
blending for the opacity series. Those films include intentional
changes of state and cannot serve as continuous stability runs.

The ZIP run in `h13-forest2` completed 9,515 measured lighting frames
and 9,000 sampled Ray Reconstruction evaluations with no reconstruction
fallback. The game covered 68 geometry mismatches. The new
`lamps_replay --found` reported zero lit records for 9,444 detections
of Cloud's blade. The mine, cabin and bridge composites passed GPU
validation with each scene's SampleGI and mesh inputs. The 0.0.14
priority remains interiors, light leaks and flashes.

## Private lighting preview 0.0.12

The [tree on the Gongaga climb](RayTracing/docs/lighting-tests.md#the-low-branch-beside-the-climb)
used to swing through its own stationary ray geometry. RenderDoc event
4242 of frame 25557 identified the two sections of prefab 15 and its
12-frame per-vertex animation. One full-detail tree and three nearby
plant types now follow the game's clock by default. `FoliageWind=0`
and a restart restore stationary geometry. Unverified meshes and clips
stay at rest. A partial reservation failure releases the optional
ranges. The seven independent BLAS refits share one final barrier.

On the [same-camera PT test](RayTracing/docs/lighting-tests.md#same-camera-with-path-tracing)
the span between the 5th and 95th percentiles of brightness on the
lower leaves fell by 74%. Median cost at this camera was +0.21 ms
per rendered frame. The [meadow results](RayTracing/docs/lighting-tests.md#grasslands-in-motion)
support keeping the existing scenery threshold and dither settings.

See `private/v12/Gongaga-0.0.12.html`, `Gongaga-leaves-v0.0.12.mp4`
in the same folder, and `captures/nr31-vab`.
The `vdir`, `vids` and `vtree1` films carry GPU data in the rightmost
720 columns. Do not use `vwatch` for sun measurements. The full lighting
mode skipped that pass. The private probes and benchmark add-ons are
diagnostic only.

All 25 GPU tests passed under validation. The comparison report
matches 0.0.11 byte for byte, including the same five differences
from the stored baseline. Fast checks and the RenderDoc pose tests
passed. See [route checks](RayTracing/docs/lighting-tests.md#preview-route-checks)
for coverage and limitations.

Local ZIP `3c92800519ccc6c9`, add-on `767021c22e904ea7`.

## Private lighting preview 0.0.11

[Brief dark patches at the Gongaga gate](RayTracing/docs/lighting-tests.md#isolating-the-ground-dips)
corresponded to groups of rays hitting shade at once. In RT Performance
each offset in a 3 × 3 tile now chooses its own pairing. Single-ray scenery
uses [nine sampling strata](RayTracing/docs/lighting-tests.md#keeping-the-ray-budget).
No setting changes. The [median paired cost](RayTracing/docs/lighting-tests.md#cost-at-the-gate)
was +0.097 ms per rendered frame at one stationary RT camera.

[Repeat the gate film](RayTracing/docs/lighting-tests.md#full-resolution-check-in-0011)
before changing this. Two RT Performance steps went from 10 to 1
severe dips in 1,312 frames and from 32 to 4 below half the reference.
The remaining one in `sp3/rtback` at frame 125 is visible. A separate
[wind and 2× check](RayTracing/docs/lighting-tests.md#repeat-with-live-wind-and-2-frame-generation)
also recorded dips in both modes. The change reduces the problem.
Keep checking it on other surfaces, in motion and near masked foliage.

All 25 GPU cases passed with validation. Compared with 0.0.10,
the baseline tool adds just `seen_player` to the four previous
differences. Sixteen sampled values in nine lines changed, at most
0.85% (6.012 to 5.961). The shadow checks passed. The stored
baseline remains unchanged.

Local ZIP `657b14ee46e9c05a`, add-on `6f239608f5735595`.
See `private/specks31/Gongaga-0.0.11.html` and `captures/nr31-sp*`.
The `sp1` films contain ray data in their last 256 columns.
`sp2` ended early when the writer timed out. Use `sp2b` for the
sampling comparison. The trial programs in the private folder
contain temporary instrumentation. Keep them out of packages.

## Private lighting preview 0.0.10

The [Gongaga clothing blackout](RayTracing/docs/lighting-tests.md#stationary-clothing-blackout-in-gongaga)
came from [earlier poses entering the same lighting scene](RayTracing/docs/lighting-tests.md#why-two-poses-entered-the-same-scene).
`ViewKey` keeps the frame's low byte independent of camera translation.
Replaying 942 views found 55 pairs of conflicting frames within the draw
history with the old key and zero with the new one. There were no dress
or jacket blackouts in 1,820 scored PT frames across the final 1× and 2×
films. The lighting shaders keep their original ray origins.

[Ground specks at the gate](RayTracing/docs/lighting-tests.md#quality-options-at-the-gate)
remain reproducible. RT Performance had dips in 10 of 1,312 frames and
Global illumination Quality in none of 696 on the same visit. An earlier
Quality test caught one. The source of the drops before reconstruction
is still open.

[Live wind](RayTracing/docs/lighting-tests.md#live-gongaga-wind-on-nearby-foliage)
is opt-in. Set `FoliageWind=1` under `[FF7RebirthRayTracing]` and
restart. Three nearby plant types in Gongaga use their measured clips.
The grass detail and opacity controls are independent. Moving leaves
received both camera and sunlight hits. The median paired cost was
+0.42 ms per rendered frame at one steady PT camera. Compare moving
shadows against the still geometry before changing the default.

All 25 GPU cases passed with validation. The baseline comparison is
byte-for-byte identical to 0.0.9. The same four reports differ from
the stored baseline, which remains unchanged.

Local ZIP `0d59b73e723448b6`, add-on `b0dd4dc15e39ba6a`.
See `private/livewind31/Gongaga-0.0.10.html` for the route, readings
and wind overlays. Keep recordings and private diagnostics local.

## Private lighting preview 0.0.9

[Gongaga grass detail and wind](RayTracing/docs/lighting-tests.md#gongaga-grass-detail-and-wind-in-009)
covers two RenderDoc captures, the live geometry selector and the
weighted wind replay. The local lighting ZIP (`27a4b83d9d6ba155`,
add-on `c42ca73925f3711a`) enables `GrassLod` with `NativeVegetation`.
Set `GrassLod=0` under `[FF7RebirthRayTracing]` and restart to test
the previous geometry without changing opacity. Only the verified
Gongaga blade group uses the extra cuts.

Across the jungle route, PT agreement rose from 85.42% to 93.75% and
full RT from 84.57% to 93.65%. Beyond 20 m both modes had fewer than
0.7% early hits on tagged grass. Both prepasses showed stationary blades.
Other plants moved. The type 0 solver matches them in offline CPU and
GPU replay. See 0.0.10 above for the live trial and its cost.
Keep the measurements in `captures/gongaga-31`, `captures/nr31-gw*` and
`private/wind31` separate from the public files.

The [timing check](RayTracing/docs/lighting-tests.md#grass-detail-cost-at-the-jungle-approach)
found a +0.15 ms median paired change for a steady PT camera. All 25
GPU cases passed. The baseline diff lists the same three differences as
0.1.8 and the expanded `cut_generated` report for five new fixtures.
The old baseline was left intact. Local comparison and timing data are
in `private/wind31/Gongaga-0.0.9.html`.

## Private lighting preview 0.1.8

[Native grass sampling](RayTracing/docs/lighting-tests.md#native-grass-sampling-in-018)
is now in the combined lighting build. The local ZIP (`7ad70254942cde4f`,
add-on `9eb1dd17f96c9351`) enables it by default for the Corel tuft and
the grass blade shared by the Grasslands and Gongaga. `NativeVegetation=0`
under `[FF7RebirthRayTracing]` and a restart restore the packed test.
No change to the visible 0.40 cutoff, indirect rays or unrelated plants.

The extracted add-on improved 158 default-setting gameplay checks with
one tie. Save loads in a single process reproduced both masks, left
Costa's palm views alone and recovered the tuft on returning to Corel.
One fit call used the packed fallback on the Costa pan. Watch too-close
hits on distant Gongaga blades. Moving silhouettes and wind remain open.
The fast check, ten-level R8 comparison, descriptor resubmission and 25
GPU cases passed. The three baseline differences match 0.1.7.
The [meadow timing](RayTracing/docs/lighting-tests.md#dense-meadow-timing-in-018)
measured a median 0.575 ms per rendered frame added over three pairs
on this PC. Local evidence is in `captures/nr31-*` and `private/native-ready31`.

## Private lighting preview 0.1.7

The [hair pass](VegetationAndHairFix/docs/layered-hair.md#sharing-reads-in-the-hair-pass-2026-12-31)
now shares the reads for nearby pixels. Its cost in the tightest cabin shots
fell from 1.08 to 0.84 ms. The extracted add-on (`8cce1da219f8fb44`,
ZIP `e8b4bec9e43e2169`) kept the sunlight improvement in another Corel
gameplay pose. The increase in fine shimmer still warrants a look in motion.

The fast check with `-Build` now compiles the separate hair GPU test too.
The extracted add-on, profiling build and rebuilt GPU test contained identical
`Resolve` bytecode. The last pixel test and all 25 lighting GPU tests passed
with the same three baseline differences as 0.1.6. The native grass experiment
and the GPU timing queries remain outside the ZIP.

The [25 matched flights](RayTracing/docs/lighting-tests.md#private-flight-comparison-2026-12-31)
show fewer long frames, with two severe stalls near 96 seconds still to diagnose.
PT Performance averaged 50.06 FPS against the 55 FPS goal.

## Private lighting preview 0.1.6

The [moving cabin replay](RayTracing/docs/recon.md#first-light-in-the-moving-cabin-2026-12-31)
found a dark second frame on people just after the camera cut. PT and
full RT now trace a subset of the moving surfaces first in shots where
they fill at least half the view. Hair received 98% of its settled indirect
light on frame two, up from 55%. This is a measurement before Ray Reconstruction.
The [sunlight changes below](#private-lighting-preview-015) carry over.

The extracted add-on (`712163334b6b819e`, ZIP `047541825d468f79`) matches
the fast build. All 25 required GPU tests passed. The three existing
[baseline differences](RayTracing/docs/lighting-tests.md#gpu-validation-on-015-and-016-2026-12-31)
remain. The separate 12-cut cabin replay passed with GPU validation
at seed 10317.
The native grass sampler remains a private experiment.

## Private lighting preview 0.1.5

The [hair comparison in outdoor gameplay](VegetationAndHairFix/docs/layered-hair.md#sunlight-at-gameplay-distance-2026-12-31)
found that sharing light across distant strands filled in shadows between locks.
The revised shader reduced detail error by 30–32% on Cloud and a nearby NPC
in Corel. Fine detail changes a little more in motion. The existing opacity,
sunlight model and close-up filter remain in use.

The extracted add-on (`8574d4a1df317b81`, ZIP `1905b8e97a4cf187`) matches
the combined build tested in Corel in both ray tracing and path tracing.
The preview leaves the native grass sampler in the separate experiment below.

## Private lighting preview 0.1.4

The local preview adds a shadows and AO shortcut and reports renderer startup
in the lighting panel. It keeps the production vegetation masks. The
[Corel triangle coverage and four-bit trials](RayTracing/docs/lighting-tests.md#corel-triangle-coverage-before-opacity-testing)
found geometry within 1% of visible depth at every tuft sample. Filtering
four-bit opacity helped at the default visible cutoff but increased premature
hits and regressed at 0.50. The [same-ray sweep and Chapter 13 routes](RayTracing/docs/lighting-tests.md#same-ray-opacity-sweep-and-chapter-13-routes)
test separate cutoffs. The manual saves are in the profile and in
`build/test_saves` as `gongaga_jungle.sav` and `grasslands_meadow.sav`.
Automatic replays recognize matching manual slots. The diagnostic builds
and their nonstandard depth dumps are private.

The [Chapter 13 RenderDoc captures](RayTracing/docs/lighting-tests.md#chapter-13-renderdoc-captures)
show the same blade mask at three resolutions. The Gongaga 4217 difference
was BC4 interpolation. All four replays matched the GPU-qualified CPU
decoder exactly. See the private capture index in
`captures/rdc-grassland-13/README.md`.

[Graphics tools](RayTracing/docs/graphics-tools.md) covers RenderDoc,
PIX, Nsight Graphics and Ghidra. Use `RayTracing/tools/capture_dxr.ps1`
for a paired offline DXR capture. Keep separate game and add-on evidence.

The [Corel distance test](RayTracing/docs/lighting-tests.md#corel-opacity-by-distance-and-camera-motion)
found that fixed 1024² filtering lost distant matches. Replaying the
original BC4 mips with projected UV gradients, 16× anisotropy and the
measured −1 view bias improved camera depth agreement at the default
cutoff from 86.47% to 99.20% in [Corel](RayTracing/docs/lighting-tests.md#corel-opacity-with-projected-uv-gradients)
and from 81.57% to 98.33% in the [Grasslands](RayTracing/docs/lighting-tests.md#grasslands-blade-opacity-with-projected-uv-gradients).
Both cutoffs and all 142 sampled views improved.

The [live two-material trial](RayTracing/docs/lighting-tests.md#live-grass-opacity-trial)
then raised first-hit agreement from 86.46% to 97.89% in Corel and
81.69% to 96.72% in the Grasslands. The dense meadow still had more
early hits after the walk. Three paired PT runs cost a median 0.33 ms
per rendered frame and 30 MiB of dedicated GPU memory. Keep the
installed preview unchanged.

The [native R8 build](RayTracing/docs/lighting-tests.md#live-native-opacity-on-grass)
now runs in both lighting modes. First-hit agreement on the two target
materials rose from 86.34% to 99.22% in Corel and 81.55% to 98.08% in
the meadow. Early hits decreased on both routes. Three paired PT
runs cost a median 0.34 ms per rendered frame and 22.5 MiB.
The [clump measurements](RayTracing/docs/lighting-tests.md#where-the-meadow-darkens)
show more occlusion and lower median luminance near the roots. Leave
the existing [scenery cutoff](RayTracing/docs/lighting-tests.md#scenery-opacity-with-the-clock-stopped)
at 0.40 with noise off. Test partial edge coverage while moving before
considering a wider change.

The two fixed material signatures and descriptor binding need more
work before general use. Check the CPU descriptor lifetime and rare
fallbacks on the shared sun pass. The source diff, temporary preview
launcher and builds are in `private/native-grass`. The earlier manual
sampler is in `private/leaf-live`. See `captures/dxr-tools/README.md`
for the evidence.

The extracted add-on (`6806194a906ca6e3`, ZIP `a74da2cb4e759432`) passed
the Kalm F2 check in shadows and AO mode, starting disabled with FG off.
In preview-014-kalm, renderer ready / fit confirmed took 2.66 / 3.51 s
on the first enable and 0.01 / 0.15 s on the second. This tests the
profile through the replay harness. Check the ReShade button by hand
and repeat the flight benchmarks before release.

Fast checks and all 25 GBV cases passed. The saved baseline comparison
reported 22 identical outputs. Lighting profile checks rose from 42,940
to 43,100. Both prop mask reports reflect the discarded-list retry from
`e7820572`, with zero missed slots, changed recycling counts and no
solid sections after three frames. The baseline remains unchanged.

## Verification and recovery

- [Choose the checks for a change](docs/development.md#verification) and see [draw planning](RayTracing/docs/map.md#draw-planning) for character and prop scheduling.
- For interrupted operations see [session recovery](docs/development.md#session-recovery), [installer recovery](docs/development.md#installer-recovery) and [texture switches](TextureUpscaler/docs/perf-testing.md#interrupted-switches).
- [Engineering changes](#engineering-changes) follow the open work and local inventory. Use the [review rubric](docs/review-rubric.md) for assessments.

The GPU suite requires 25 cases, including 20 that run without captures with `--synthetic`. Compare the results with the saved
baseline before updating it. Both local baselines include the generated cut and lighting changes.
See the [baseline review](docs/development.md#baseline-review-on-2026-12-30) and [delayed submission comparison](docs/development.md#delayed-submission-comparison-on-2026-12-30).
See [fixture recreation](docs/development.md#recreate-the-five-required-scene-cases) and the
[player and shot repeat check](docs/development.md#player-and-shot-lighting) for the cache changes and limits.

<a id="lighting-preview-handoff-2026-12-30"></a>

## Historical lighting preview through `69e8059` (2026-12-30)

The test counts below describe that build. Keep the installed 0.1.2 and private builds separate.
The ZIPs below predate these changes. On this PC read the **last entry first** in
`private/overnight-1230.md` for local paths, recovery state and trial builds. The overnight
run ended. Its earlier instructions and time limits are historical.

The [Costa palm refit](RayTracing/docs/lighting-tests.md#refitting-the-shared-poses)
restores some shadow motion. Weaker motion, jumps on turns and cost
across more plants remain open.

### Changes and remaining risks

- Fixed stale water samples, opaque cabin grain and hair history across generated frames.
  [River measurements](RayTracing/docs/lighting-tests.md#river-frame-times-with-the-fade-and-material-cache)
  supersede the cost task below. Keep pickup redraw disabled after collection and exit failures.
- All 81 RT combinations and both PT presets passed the Kalm sweeps with a repeat.
  [Cold F2 activation](RayTracing/docs/lighting-tests.md#f2-cold-start-2026-12-30)
  fell from 6.59–6.85 s to 3.40–3.73 s in RT. Kalm door flashes, forest entry fallback
  and performance remain open. See the roadmap for release criteria.
- Local preflight passed. The preview GPU validation passed 22 available tests, with 28
  missing captures skipped. Retain the crowded-light eye test threshold and follow up
  the intermittent miss. One forest film hit the known rig fault on exit at
  `exe+0xb58879`. Recovery restored saves and settings. See [shutdown notes](docs/one-addon.md#the-game-that-does-not-close-2026-12-24).

## Open

- The [lighting roadmap](RayTracing/docs/roadmap.md) owns release criteria. Keep lighting separate from the private five-part candidate.
- [Earlier investigations and backlog](docs/handoff-20261229.md#open) include the chapter-opening comparisons, remaining release work and deferred experiments.
- [Previous builds and installation](docs/handoff-20261229.md#dynamic-dlss-frame-generation-2026-12-29) records the installed profile and how to undo it. No publishing without approval.

## Only on this PC

Read the [local inventory](docs/handoff-20261229.md#only-on-this-pc) before changing a build or staging a save.
Follow the current [game session rules](AGENTS.md#working-on-the-game). Older procedures in the archive are historical.

## Engineering changes

[Vegetation and hair recordings](VegetationAndHairFix/AGENTS.md#recording-lifetime)
hold replacement pipelines, blend resources and descriptor tables until their own GPU
work completes. [Offline checks](docs/development.md#hair-and-frame-generation-checks)
cover a resize with an older list submitted last.

[Street and ship diagnostics](RayTracing/docs/lighting-tests.md#street-and-ship-follow-up)
cover the shared character mask fix and outstanding shadow comparisons. Water reflection
passes now have [separate shader includes](RayTracing/docs/map.md) with common CPU/GPU constants.

Test saves publish only after verification and recording the pending file identity. Texture switches
can [resume in either direction](TextureUpscaler/docs/perf-testing.md#interrupted-switches).
Ray Reconstruction [tracks command list completion](NpcMotion/docs/ray-reconstruction.md#command-list-completion-2026-12-30).
[Probe lists, direct light, water and reflections](RayTracing/docs/map.md#runtime-ownership) pin resources
until their GPU markers complete. Ray Reconstruction holds independent references to hit distance, subsurface, blur and pre-blur color until its own list finishes.
[Replay recovery](tools/session/replay.py) owns durable transitions under the profile lock.
[Archived test counterparts](RayTracing/docs/lighting-tests.md#archived-regression-counterparts) use newer
local recordings and keep their results separate from the original baselines.
The vegetation patch queue now limits pending jobs and retained payload.

Session tools now [reserve profiles across checkouts and defer recovery during Steam launches](docs/development.md#session-recovery).
The [engineering review rubric](docs/review-rubric.md) fixes the criteria and weights for future assessments.

The [part inventory](Combined/parts.csv) drives CMake, settings assembly, standalone eligibility and package dependency notices.
See [the renderer map](RayTracing/docs/map.md#probe-shader-and-device-settings) for the probe shader split
and per-device memory settings. Texture pack switches require a complete pack and a closed game.

The [developer guide](docs/development.md#session-recovery) covers interrupted save swaps and GPU baseline replacement.
NpcMotion's RR guide pass now owns its GPU resources in `rr_guides.cpp`. The camera history thresholds
in `rr_camera.hpp` have CPU coverage in local checks and CI.

[Development guide](docs/development.md) · [Renderer ownership](RayTracing/docs/map.md#runtime-ownership)

The [renderer source map](RayTracing/docs/map.md#source-directories) covers the subsystem directories.
Lighting callbacks separate draw routing, scene preparation, local shadows, lamp collection and reconstruction.
Shader variant specs may use subsystem paths or unambiguous historical filenames.

The [tools index](tools/README.md#directory-guide) maps commands to their new directories. Environment capture
separates generation storage, rebuild scheduling, command recording, readbacks and fit feedback.
A/B recovery journals temporary files before renaming them and preserves conflicts for a retry.

NPC Motion keeps memory patches, shader reflection and draw callbacks in separate files. Its CPU test covers repeated poses across generated presents. Capture history rejects expired scene serials and resets its watch, verdict and cut state with the device.

The startup worker belongs to the device. Capture toggles, diagnostics and settings have separate files.
The draw pass owns shadow caster membership and resets it on device teardown. Pipeline registration
owns cache invalidation. Recording passes expose read-only counter views. The capture allocator and
device startup have CPU-only tests on Windows and Linux.
The shared queue preserves pending settings under log pressure. Local and CI CPU checks use the same inventory.
The light and indirect passes own their histories. Device shutdown clears pending guide requests, lamp lists,
camera history, sky estimates and water inputs. Diagnostics read copies of pass data.
Texture builds retain cached progress on failure and leave existing packs intact. See the [cache migration
instructions](TextureUpscaler/docs/batch.md) for older caches.
