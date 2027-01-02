# DLSS model and HUD checks

Private Combined candidate, 2026-12-20. The model families use different letters. Our ray-traced
shadows and AO require Ray Reconstruction. SR tests here ran with both RR and the custom lighting off.

## Recommended setup (2026-12-26)

The [lighting's setup guide](../../RayTracing/docs/setup.txt) keeps the settings for playing separate from the
[DLSS 310.9.16 SDK](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16) pinned in `tools/fetch_dlss_sdk.ps1`.
At 4K on the test card, start at 50% input with RR Auto for lighting. With the lighting off, or in the release, which
has none, SR's Auto asks for the model NVIDIA recommends. The slower SR model makes no difference while RR runs.

**NVIDIA's files a player should have** (2026-12-27): `nvngx_dlss.dll` 310.9.16, from the `bin/x64` folder of
[Streamline 2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16), in the game's
`Engine/Plugins/DLSSSubset` and `StreamlineSubset` (both `Binaries/ThirdParty/Win64`). That brings SR's L and M. That
folder's other 15 files, for all of the second one's 16, allow Frame Generation's preset B and are a matter of taste:
[what they change](#what-the-generated-pictures-hud-looks-like-2026-12-27). The game ships Streamline 2.8 with DLSS
310.3; everything else of ours works on those too. `../tools/nvidia_files_session.py` drives one session on a folder of
such files and puts the installed ones back.

The overlay reports RR's loaded version and the hint used when creating the current view, including the
older-library fallback. A later menu selection only applies when the feature is recreated. An ambiguous
or missing version reads as unknown. The version check reuses the module scan at creation.

## Super Resolution

`SuperResolutionPreset=-1` (Auto) is the default again since 2026-12-27 (the user: "Doesn't NVIDIA recommend only presets
K-M?"). For a day it was `0`, the game's own hints: E, the model of DLSS 3, which NVIDIA's guide of 31 March 2026 calls
deprecated. The reason for that day was the cost, nearly the whole cost of our mods without lighting. The flight of
Chapter 12, 4K Performance on an RTX 5070 Ti, one part at a time (`tools/compare_film.py record`, seconds 3 to 59,
unfilmed):

| Loaded | GPU ms | fps |
| --- | ---: | ---: |
| Only the frame limiter, its limit off | 6.09 | 162.7 |
| NPC Motion, the game's own model | 6.08 | 161.4 |
| NPC Motion, K | 6.97 | 142.3 |
| NPC Motion, `-1` (M in this mode) | 7.57 | 131.1 |

The release's five parts together, the whole flight (seconds 3 to 146, two runs each, 310.9.16 files, 2026-12-27):

| | fps | slowest 1% |
| --- | ---: | ---: |
| Frame Limit alone | 164.8 | 93.1 |
| all, E | 160.9 | 93.0 |
| all, K | 141.5 | 83.9 |
| all, Auto (M) | 130.3 | 78.9 |

Auto uses the D3D12 device's adapter LUID to identify RTX 20/30 and corresponding workstation cards, and asks for K
there. For a library older than 310.5 it asks for K too. Otherwise the hint is 0, NVIDIA's default for the mode.
What a hint gets, from NGX's own log (`dlss_preset_check`, built from `../tools/dlss_preset_check.cpp`, 2026-12-27):

| Library | Hint 0: DLAA, Quality, Balanced | Performance | Ultra Performance | Hint 12 or 13 (L, M) |
| --- | --- | --- | --- | --- |
| 310.3.0, the game's | K | K | F, deprecated | "not available", as hint 0 |
| 310.9.16 | K | M | L | L, M |

Both libraries still have E, J and K. NGX had its library loaded before the first creation in both, so the version is
known in time. See
[NVIDIA's guidance](https://www.nvidia.com/en-us/geforce/news/nvidia-app-dlss-4-5-dynamic-multi-frame-generation-available-now/).
Use `5` for deprecated E (CNN), or `10` through `13` for J through M.
The NVIDIA app can override the request. Restart after changing SR so the game's feature is created again.

The splash swap chain can present before NGX loads. Retrying only at frame 121 missed the main SR
creation. Retry early, then back off. In this build the hook was ready on frame 2. The game supplies
six explicit E hints. Writing only nonzero overrides would silently keep E on newer GPUs. Save and
change the six keys during SR creation only. Restore the old hints on return, using neutral zero for
a missing key. See `src/sr_hints.hpp` and `tests/rr_preset_test.cpp` for the scope and restoration tests.

With a 5070 Ti at 4K HDR, a diagnostic build saw six 5s at 1920×1080 → 3840×2160. The final two
tests saw six 11s (K) and six zeros (Auto), including the initial 1280×720 splash and the 4K creation
on frames 32–34. Two settled PresentMon display samples in each session gave 125.63 and 126.38 fps
for K, 117.12 and 118.22 for Auto. The hook sees a request. That comparison cannot identify the
model the driver selected. Different launches and scene changes also affect throughput.

## Ray Reconstruction

Auto requests F on 310.9+ and keeps the [old-library guard](ray-reconstruction.md) for the original
game. Check the loaded runtime and rerun `rr_test` for Auto, D, E and F before packaging. Do not
transfer the SR performance rule to RR. The cost relationship changes with the render size.

On 2026-12-26 all four `rr_test` runs on runtime 310.9.16 completed 613 RR frames with zero D3D12 validation
errors. NGX's own log listed F on Auto and D, E and F for their explicit requests, across all six quality
modes in each of seven creations. Separately, the ten Chapter 12 flights with lighting on in
`captures/compare/inn_72f7b0f` all requested F on Auto. The flight logs tell us what was requested.
The preset confirmations came from the offline test.

## Frame Generation

Keep the request for [UI recomposition](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md#66-enabling-user-interface-recomposition)
on by default: it is preset B by NVIDIA's own words ("User Interface Recomposition support (Preset B)", the notes of
[DLSS 310.6](https://github.com/NVIDIA/DLSS/releases/tag/v310.6.0)). Check for Streamline interposer and DLSS-G plugin
2.11+ and DLSS-G runtime 310.6+ (310.5 until 2026-12-27, a release too early).
Recheck missing versions on Present. Preserve unsupported or future option structures and retry the
game's original options if the modified request fails. With HDR, supply separate 8-bit opacity only
after acceptance. Toggle FG off and on after changing the option. The NVIDIA app can override the model.

Six local sessions used the same 4K HDR setup, with the original game files and settings restored at
the end. In the four FG sessions, RR used F at 50% input. PresentMon display FPS includes generated
frames. The stock Streamline 2.8 game still generated frames but could not request the new UI option.
An isolated test used a complete matching set of 2.14.16 libraries and DLSS-G 310.9.16.

| Streamline | UI request | FG 2× sample 1 | Sample 2 |
| --- | --- | ---: | ---: |
| 2.8 | unavailable | 119.76 | 122.44 |
| 2.14.16 | off | 120.90 | 120.04 |
| 2.14.16 | accepted | 118.27 | 118.41 |
| 2.14.16 | accepted, repeat build | 118.78 | 119.32 |

The runtime accepted options v3 → v4, the HUD-free scene and 3840×2160 R8 UIAlpha. The desktop films of that day
missed half the pictures: Windows' capture sees one of each two that Frame Generation presents together.

### What the generated pictures' HUD looks like (2026-12-27)

`tools/fg_hud.py` with `../tools/native/shown_frames.cpp`'s add-on keeps every presented picture and tells the generated ones
from the game's own. Kalm's inn, 4K HDR, 2× at 48 shown frames a second, the Commands Menu open, the camera turning
slowly, four turns of 38 generated pictures a session. The HUD is what stays the same in all the game's own pictures;
the share of it more than 8 of 255 levels off in the generated ones, as the mean of each turn:

| Streamline | DLSS-G | Preset | HUD off in generated pictures | The scene behind the menu's panel |
| --- | --- | --- | --- | --- |
| 2.8 (the game's) | 310.3 | A | 0.10-0.11% | faint, as in the game's own |
| 2.8 | 310.9.16 | A | 0.09-0.11% | faint |
| 2.14.16 | 310.9.16 | A, two sessions | 1.7-2.8% | far too strong |
| 2.14.16 | 310.9.16 | B, two sessions | 0.4-1.6% | far too strong |

The game's own pictures are 0.00-0.16% off. With 2.8 the scene around the menu's text is torn in generated pictures
(ragged blocks, pieces of letters); with 2.14.16 it is clean. The minimap's compass letters double with both presets
while the map turns. A very fast turn stops generation for a while.

**Why the panel turned see-through, and the fix (2026-12-27).** First read as a lost frosting; the game blurs nothing
there. It mixes in linear light, `shown = UI + (1 - opacity) * scene` (98% of the scene's detail measured under the
panel, so faint beside the panel's light that it does not show). DLSS-G takes the UI out of the shown picture and lays
it over the generated scene **in the HDR10 codes themselves**: its own textures (`shown_frames`' "textures") hold
`code(shown) - (1 - opacity) * code(scene)`, to 0.0007 of a code. Under that panel the scene's share is 0.05 in codes
and the opacity said 0.78. So `fg_ui_alpha.hlsl` writes the opacity that gives the game's mix in codes,
`1 - (code(UI + (1 - opacity) * scene) - code(UI)) / code(scene)`, from the two pictures that the game tags.

| Streamline 2.14.16, preset B, slow turns | Menu off | Members panel off |
| --- | --- | --- |
| The game's opacity (0.3.0 of that morning), three turns | 1.06-1.19% | 0.49-0.55% |
| Converted, two turns | 0.010-0.012% | 0.000-0.001% |
| The game's own pictures, all five | 0.01-0.05% | 0.00-0.03% |

The pass takes 0.13 ms a rendered frame at 4K on an RTX 5070 Ti (0.06 before; `fg_ui_alpha_test` times it).
Preset A gets no converted opacity: the tag is only sent once recomposition is accepted. Not tested: battle, other
menus, more than 2x, SDR (the pass runs on HDR10 tags only). Hence the guide: the newest files for everyone.

Keep separate runs for each HUD preset, checked by `UIR=` in the log. The options log only prints changes.
Counting calls on 2026-12-29 showed that the game repeats its FG options while FG is on. Reflex settings
arrive separately on mode changes and can precede FG by many frames.

### World pickup markers (2026-12-29)

At the Chocobo Stop by Training Gym in Corel, look south down the road toward three plants.
In 4K HDR the pickup diamonds **and their stems** appear in Slate's CompositeSDRTexture
and the HDR UI image. They already follow the game's UI path. No screen mask or additional
draw is needed. For a motion check use `fg_hud.py record` during a slow turn at fixed 2×
and inspect a generated frame between adjacent game frames with `picture`. The stationary
HUD metric excludes these moving markers. Even with recomposition accepted, a thin stem
and even the diamond outline can split during the turn. The patched path tracing run
kept UIR enabled through 38 generated frames of a pan. That run did not repeat the
warning, so the warning branch was verified with the stub runtime.

In a path tracing run, Streamline accepted Preset B and then repeatedly returned
[`eWarnOutOfVRAM` (39)](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/include/sl_result.h)
while still generating frames. Retrying v3 on each warning withdrew our UI request and
stopped sending the corrected opacity. For a repeated accepted mode and frame count,
preserve the UI path and propagate the warning. Adaptive and dynamic repeats must also
match the applied multiplier and ceiling. A first warning cannot establish acceptance.
The accepted viewport, render and display sizes, buffer count, formats and queue mode must also match.
A change requires a fresh success, as does a return from an unknown options version. A real error
still takes the fallback. `dynamic_fg_test` simulates these transitions and a burst of 100 identical warnings.

#### Can we supply marker motion?

[Streamline sections 5 and 6.6](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md)
describe a dense scene motion field with matching depth. Recomposition interpolates
the UI separately. Neither the [resource tags](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/include/sl_core_types.h)
nor the [NGX DLSS-G inputs](https://github.com/NVIDIA/DLSS/blob/main/include/nvsdk_ngx_defs_dlssg.h)
expose UI velocities. Rebirth tagged 1920×1080 depth and motion, with HUD-free
colour and UI at 3840×2160 here. Keep the scene motion intact under markers.
A stem crosses surfaces at several depths. Its motion belongs to its anchor.

In the Corel adaptive run (`captures/fg-anchor`), frames 30–34 form a four-present
interval plus its starting frame. The pickup patch shifted about four pixels left
by phase correlation. The halfway picture still split the stems. Use the present
times for each interval because the capture itself can change the multiplier.
A separate compositor would need clean scene pictures, the marker layer removed
before generation, and a way to draw it at each intermediate position. First test
tracking on UI-only frames offline, including overlapping markers and disappearances.

#### Offline marker tracking (Corel, 2026-12-29)

`NpcMotion/tools/marker_motion.py captures/road-traced/swing/clip.npz --preview preview.png`
uses only Slate transmittance for detection. The local clips contain 80 consecutive
BGRA8 crops of CompositeSDRTexture at 4K, x=1536..3455 and y=672..1375. The other
clip from this session is `base` (F2 off). Five more are in `captures/road-first`.
The temporary readback instrumentation was removed after testing.

Find the cap of a narrow stem and check for a diamond above it. This still works
when two diamond outlines merge. Match unambiguous endpoints first. Use their
common displacement to resolve close pairs, rejecting missing or uncertain matches.
For every interior frame, predict the midpoint from its neighbours and compare
against a unique detection within 14 pixels. The midpoint assumes equal spacing
and tests position only. The preview blends shifted image patches from the endpoints.
Its plain blend is a simple control, not DLSS-G output.

| Clip | Middle detections | Predictions | Matched | Median error, hold / tracked (px) | Tracked p95 (px) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Path tracing, swing | 186 | 185 | 184 | 6 / 0.50 | 0.71 |
| F2 off, base | 230 | 227 | 225 | 0 / 0 | 0.50 |
| First session, walk | 234 | 226 | 226 | 0 / 0 | 2.05 |
| First session, rest | 234 | 234 | 234 | 0 / 0 | 0 |

Three markers over 78 middle frames give 234 possible positions. Merged stems
cost coverage in the traced pan. Errors are conditional on matching. The same
detector provides the reference, so these figures cannot rule out identity swaps.
The missing-marker check is synthetic (`NpcMotion/tools/test_marker_motion.py`).
The offline tests do not exercise frame generation.

#### Live pickup trial (Corel, 2026-12-29)

Set `FF7_MARKER_TRIAL=1` in the build environment and run
`./build.ps1 FF7RebirthModsLighting marker_trial_test`. Clear the variable and
rerun the build for normal binaries. Run `build/NpcMotion/marker_trial_test.exe`
with the game closed. It checks GPU extraction, nearby UI, midpoint redraw,
disappearance and stale presents. An optional raw 1920×896 BGRA8 Slate crop
starting at (1536,640) exercises extraction on captured input.

The original 2× trial (48fe044) separated isolated diamond-and-stem shapes from Slate before composition.
It tracks the caps on the GPU, then redraws the current artwork over the first
present at half displacement and the second at the current position. It does
not change scene motion vectors. Small diagnostic ticks at (1536,640) record phase
and counts. The first-present assumption agreed with pair timing on all 38
interior generated frames of one 82-present 4K HDR10 pan near the Training Gym
(path tracing, preset B, fixed 2×, displayed limit 72). All three markers were
active throughout. The strongest vertical line responses over rows 873–963
were within 0.5 px of the neighbouring game frames' horizontal midpoint in
109 of 114 cases (mean absolute error 0.43 px, worst 1.5 px). This measures
screen motion, not world accuracy. In a separate pass with extraction rejected
by the earlier length guard, the generated frame showed doubled lines and diamonds.
Local comparison in `captures/marker-four/compare.png`, measurements in `midpoints.csv`.

#### Full-frame pickup trial (Corel, 2026-12-29)

Same build flag and test command. A matching HDR10 back buffer must have been
seen before extraction. The shader scales its geometry at 1920×1080, 2560×1440
and 3840×2160. A reciprocal nearest match is required before removing a marker.
Two neighbouring markers can move together when their displacements agree
within two pixels per axis. Their shared pixels have one writer. Ambiguous
matches, larger clusters, a touched perimeter or an incomplete stem can leave
the UI with the game. Candidate overflow skips the batch.

The GPU counts presents between Slate updates. Two consecutive groups of the
same length (2–6) enable interpolation at 1/N through N/N. A resize resets
history. An unexpected change can still affect the first changed group before
we see the new count. NVIDIA Dynamic mode is excluded. In the trial the first
four HDR10 pixels carry the zero-based phase, cadence, detections and active
count in their low ten bits during a stable group.

For the live test only, requested three generated frames through Streamline
and capped output at 144. The game counter confirmed four presents per render.
Three 82-present 4K HDR10 pans with path tracing and preset B showed all three
pickups active in every capture. All 57 gaps over 15 ms followed phase 3.
Using the strongest vertical line responses on generated frames relative to
linear interpolation of the adjacent game frames gave these horizontal errors.

| Pan | Measurements | Mean absolute error | Worst |
| --- | ---: | ---: | ---: |
| Separate markers on right | 171 | 0.33 px | 1 px |
| Overlapping gold and silver pair on left | 114 | 0.42 px | 1.5 px |

Local crops, measurements and labelled examples are in `captures/marker-five`.
The GPU test covers all 15 resolution/rate combinations with synthetic inputs.
Lower resolutions, other rates in this revision, and the final short-stem
bottom-edge and occluded-side guards have only been tested offline.

Keep this development-only. Full-frame copies and a 63 MiB scratch buffer
need performance testing. UI white is approximated at 203 nits. The experiment
assumes a single swap chain. UI scaling, camera cuts, rapidly changing cadence,
and unrelated artwork inside a pickup footprint need further testing.

#### Pickup transitions and cost (2026-12-29)

The development trial observes accepted Streamline options and the existing
DLSS history-reset counter. A camera reset, missed option changes or a resize
discards motion history. When the observed rate agreed with the accepted one,
a single announced multiplier change keeps tracking and uses the new spacing
immediately. Unannounced driver overrides still need two equal groups to lock.
Returning the current Slate draw to the game abruptly can lose the first
generated pictures because the previous input had no markers. In the original
switch test all three pickups vanished for three presents going from 2× to 4×
and one going back. Count diagnostics alone miss this. Inspect the artwork.

The shader checks every proposed intermediate position against unrelated
Slate pixels before extraction. A collision rejects both members of a pair.
A transparent gap below the stem limits extraction so detached UI stays put.
These shape tests cannot distinguish all UI painted directly on top of a marker.

With the game closed, `marker_trial_test` measures 32 groups after four warmups
per rate using D3D12 timestamps. The 4K input contains three synthetic markers
including an overlapping pair. Upload, readback and the game's work are excluded.
On a 5070 Ti median GPU work across runs was about 1.1 ms at 2×, 0.9–1.5 ms at
4× and 1.2 ms at 6× per rendered frame, including all redraws. Empty timestamp
intervals were under 0.002 ms. GPU clocks were not locked.

Before the continuous switch fix, a stationary Corel view at uncapped 4K HDR,
path tracing and 2× gave 71.7 presents/s bypassed and 71.3 active. A temporary
test switch bypassed both extraction and presentation in the same process.
PresentMon blocks were off/off/on/on/off/on/on/off, six seconds each, using
seconds 1.0–5.7 of each. The first control pair gave 70.1 and 70.0. Later
controls reached 73.4, so the smaller on/off difference is inconclusive.
Local data in `captures/marker-six` includes `pm.csv`, `blocks.csv`, map and
fast travel captures and the first rate switches. Test-only controls are absent
from the committed code.

A follow-up switch capture caught intermittent one-icon losses. The movement
guard rejected even faint antialiasing that the perimeter check accepted. Both
now use the same opacity threshold (12/255). In the final 4K test, three
82-present captures (2× to 4×, back to 2×, and up again during a pan) kept
three active markers throughout. In the two stationary clips each of the
492 icon crops matched its initial template above 0.85 normalized correlation.
In the pan the strongest three line responses moved at most three pixels per
present. See local `captures/marker-eight/switch.png` and `validate.py`.
The gold/silver variants differed between runs. The earlier map transition
stopped redraw as the map opened, and fast travel logged two history resets.
True occlusion or losing a match can still hand a marker back abruptly.
Adaptive oscillation, false positives across other HUDs, and performance
outside this stationary view remain release risks.

#### Rechecking the separated Corel pickups (2026-12-30)

Run from the repository root with the analysis Python.

```text
python NpcMotion/tools/pickup_switch.py captures/marker-eight/up.npz captures/marker-eight/down.npz captures/marker-eight/move.npz
```

Save the 400-row crop of each shown HDR10 picture as packed uint32
`frames`, its presentation time in seconds as `t` and the original
first four pixels as `metadata` in each NPZ. The checker reads the low
ten bits, verifies the phase sequence and requires three active pickups.
The last phase is the rendered endpoint. The reported errors use only
generated pictures bracketed by two rendered endpoints. A rate change
starts at phase zero. Synthetic sequences cover 2× through 6×. These
three game clips cover 2× and 4× only.

For this framing, horizontal contrast across rows 166–234 locates the
stems. Match 29 × 29 patches inside the diamonds against the first
rendered picture, from left to right. The default centre rows are
96, 113 and 133. Use `--rows` for a different starting height. The
smaller template reduces the effect of the hillside moving behind the
icon during the pan. It cannot distinguish two identical leaves.

| Clip | Generated stem positions | Mean absolute error (px) | Worst (px) | Minimum leaf correlation over all pictures |
|---|---:|---:|---:|---:|
| Up | 171 | 0.050 | 0.50 | 0.927 |
| Down | 132 | 0.019 | 0.75 | 0.925 |
| Pan up | 159 | 0.245 | 0.75 | 0.863 |

The same check rejects the older `marker-seven/up.npz` on 21 pictures
with only two active pickups. Inspect the reported worst pictures and
review the motion separately. This check assumes all three stems remain
visible, separated and in order, so use different cases for occlusion,
overlap, collection and screen exits.

#### Side exits at 6× (2026-12-30)

In Corel at 4K HDR, turn left from the three leaves near the Training Gym.
In local `pickup-1230-a/exit`, picture 53 lost the rightmost leaf and stem
on the first generated picture. At 58 the whole diamond was still visible,
centred about 26 pixels from the edge. Detection stopped at a 38-pixel
margin while the previous Slate input to frame generation had already
had that leaf removed.

The trial now clips the perimeter reads and translated artwork horizontally.
It still requires all four inner taps and checks every visible destination
for unrelated UI. The GPU test pans both ways at both sides through insets
of 48, 26, 10 and 7 pixels. It checks the stems, centres, active counts,
Slate removal and preservation of pixels across the scanline boundary.

In a second run (`pickup-1230-b/slow3`, different starting pose and speed)
all three stayed active through picture 70, including a partly clipped leaf
about ten pixels from the edge. **The final handoff still flashes.**
Picture 71 lost the remaining sliver before it faded back in. The clipped
tip also ends early on generated pictures using a cropped source. On a
wider turn the detector counted five candidates and later three with none
active. Check that route and entry separately before enabling this trial.

#### Rapid switches and separated neighbours (2026-12-30)

In a private instrumented build, override Adaptive's multiplier after
sampling every quarter second. Use the normal driver request and observe
the resulting phases on screen. This stresses changes independently of
the automatic voting policy. Cycle 3, 5, 2, 6, 4, 2, 5, 3, 6, 2 while
panning both ways. The recorder stalls rendering, so exclude these clips
from performance measurements.

Each row covers 82 actual 4K HDR pictures near the Training Gym, checked
with `pickup_switch.py`. Local crops are in `pickup-1230-c/<clip>/crop.npz`.

| Clip | Rates in order | Initial rows | Generated stem positions | Mean / worst error (px) | Minimum leaf correlation |
|---|---|---|---:|---:|---:|
| two | 2 | 94 103 125 | 120 | 0.342 / 1.50 | 0.847 |
| three | 3 | 135 143 165 | 156 | 0.378 / 1.33 | 0.835 |
| clean4 | 4 | 93 101 122 | 171 | 0.304 / 1.25 | 0.867 |
| five | 5 | 85 91 111 | 180 | 0.253 / 0.80 | 0.851 |
| mix | 6 → 4 → 2 → 5 | 93 102 123 | 168 | 0.354 / 1.25 | 0.851 |
| mix2 | 3 → 6 → 2 → 3 → 5 | 85 91 110 | 171 | 0.358 / 1.50 | 0.851 |

Turning back from about 118° exposed a separate failure. At rest
(`clump`), the three stems were 108 and 114 pixels apart. All were
detected but none redrawn. In `four`, `break` and `repro`, the first
seven pictures had zero active pickups. In `four` the left and middle
leaves faded almost completely as the pan began. The middle marker
had two neighbours within the old 116-pixel worst-case motion allowance.

The trial now assigns a shared motion only to intersecting source
footprints. After resolving the pairs, check each generated position
for collisions with separately moving groups and reject both groups
on conflict. The GPU test covers the observed spacing, a common 16-pixel
pan and three converging paths where redraw must stay off.

The repeated 4× hold reproduced the same 108 and 114 pixel spacings.
All three stayed active throughout the hold and return pan, including
the previously failing first seven pictures. The same held on two
rapidly switching pans. Local folder `pickup-1230-d` contains the repeats.

| Clip | Rates in order | Initial rows | Generated stem positions | Mean / worst error (px) | Minimum leaf correlation |
|---|---|---|---:|---:|---:|
| clump | 4 | 86 92 110 | 171 | 0 / 0 | 0.999 |
| four | 4 | 86 92 111 | 171 | 0.368 / 1.00 | 0.846 |
| mix | 6 → 4 → 2 → 5 | 95 103 126 | 165 | 0.265 / 1.50 | 0.850 |
| mix2 | 3 → 5 → 2 → 6 | 86 91 110 | 165 | 0.254 / 1.40 | 0.829 |

For these two tables add `--gold-right` to check that the distinctive
leaf stays on the right. At each matched centre take the median red
minus blue HDR10 code over 21 × 21 pixels. Require at least 80 on the
right and an absolute difference of at most 30 on the other two.
All 820 pictures passed. The check catches an artificial one-picture
swap, but cannot distinguish the two neutral leaves from each other.

This covers separated pickups. A true three-way overlap still falls
back to normal generation. Keep the trial off for players.

#### Collection and preview decision (2026-12-30)

From the three-leaf view, face 130° and move forward for about 1.65 s,
until the Grab prompt appears. Stand still, collect the middle leaf,
then record the next two grabs separately. In local `pickup-1230-e`,
the 950 × 400 crops start at (1350, 835) in the 4K picture.

* `grab2` at 2× starts with two detections and one active redraw.
  On picture 7 the right leaf is collected. Its outline lingers faintly,
  and **the surviving left leaf vanishes for one generated picture**.
  Its centre near (289, 139) in the crop is visible on pictures 6 and 8.
  The detector still sees it on 7, but the active count drops to zero.
* `grab3` at 4× starts with one detection and no redraw. Detections
  drop to zero at picture 15. Inspect pictures 13–18 as a control for
  the normal fade. This does not demonstrate successful custom redraw.

Leave `FF7_MARKER_TRIAL` unset for the preview. The current handoff
can interrupt a surviving marker when the selected pickup changes,
as well as during side exits. Test both cases before reconsidering it.

### Dynamic Frame Generation (2026-12-29)

[Frame Limit](../../FrameLimit/README.md#dynamic-dlss-frame-generation) supplies a Reflex limit in displayed FPS.
For Streamline's multiplier selection use the lower of 100 FPS and this limit. This gives 1× room to run faster.
On the game's FG options thread, check the v4 state once on entry. Asking again each frame would consume
the presented frame count another client may need. Upgrade the game's v3 options to v5 for dynamic mode,
keeping the independent HUD request. A refused request falls back to the normal HUD and FG path.
When FG is disabled the game's own mode always wins.

Adaptive uses a separate `FF7NM_AdaptiveFg` link so existing standalone callers keep the original
`FF7NM_DynamicFg` signature. The render thread sees the requested multiplier and Reflex ceiling in
one atomic load. It checks the reported maximum, then uses Streamline's
[fixed multiplier](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md#62-enabling-multi-frame-generation)
with one fewer generated frame than the ratio. For a temporary 1×, suspend generation with
`eOff` and `eRetainResourcesWhenOff`. Never add that flag when the game itself switches FG off.
An accepted ratio is a request. The Frame Limit overlay reports the measured ratio separately.

The simulation thread keeps the last unchained v1 Reflex settings and applies the new interval before
Reflex sleep when the ceiling changes. It restores the original interval when leaving automatic modes.
The [Streamline guide](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md#63-enabling-dynamic-multi-frame-generation)
describes this pairing and the VSync override. `dynamic_fg_test` exercises both hooks with stubbed driver
calls, including rejection, older and unknown versions, retargeting, VSync support and turning FG off.

### Command list lifetime and HDR opacity (2026-12-26)

With stock Streamline 2.8, the ship menu ran at 2× and 4× with path tracing. The log showed the expected
two and four displayed frames per rendered frame and `UIR=0`. The native UI pass requires a compatible
Streamline, so this session checked the fallback.

`fg_ui_alpha_test` runs the same lookup and D3D12 opacity pass directly on synthetic textures. All 47,037,654
opacity values matched, including the fifth frame through a four-texture ring, a resize from 3840×2160 to
1283×723, both byte orders and inverted alpha. A removed list and a replacement at the same addresses each
skipped extraction until a new bind. The D3D12 debug layer reported no errors. The test checks the callback
that requests state restoration. It cannot check Streamline's acceptance or the game's subsequent draws.
