# Handoff

[Lighting roadmap for 0.1 and 1.0](RayTracing/docs/roadmap.md) · Vegetation is a release priority for 0.1.

Start with `CLAUDE.md`, `RayTracing/CLAUDE.md` and [the look's rules](RayTracing/docs/look.md). The rest of
this page is mostly from 2026-12-26 unless dated later.

## Lighting preview handoff (2026-12-30)

Work through `69e8059` is committed. Keep the installed 0.1.2 and private builds separate.
The ZIPs below predate these changes. On this PC read the **last entry first** in
`private/overnight-1230.md` for local paths, recovery state and trial builds. The overnight
run ended. Its earlier instructions and time limits are historical.

### Next session

1. Check for two new manual saves before staging a replay. The requested views are a sunny
   path into Gongaga jungle near the airstrip and a Grasslands meadow west of Bill's Ranch
   with a chocobo available. Preserve the originals. Record camera and travel details,
   then repeat a stationary hold, pan and traversal under the same lighting.
2. Without new saves, continue on the [Corel tuft](RayTracing/docs/lighting-tests.md#corel-mask-thresholds-2026-12-30).
   Group `d39abe8c77625129`, prefab 0, still disagrees with visible depth at about one in five
   samples even with time stopped. Check UV and triangle alignment and opacity before
   conversion to one bit. Threshold changes traded near errors for far errors. Bilinear
   filtering of the bits helped by less than one percentage point at the visible default.
   Keep the current cutoffs. The private veg-bilin dumps use a different channel layout.
3. The [Costa palm refit](RayTracing/docs/lighting-tests.md#refitting-the-shared-poses)
   restores some shadow motion. Keep it diagnostic until the weaker motion, jumps on
   turns and cost across more plants are understood.

### Changes and remaining risks

- Fixed stale water samples, opaque cabin grain and hair history across generated frames.
  [River measurements](RayTracing/docs/lighting-tests.md#river-frame-times-with-the-fade-and-material-cache)
  supersede the cost task below. Keep pickup redraw disabled after collection and exit failures.
- All 81 RT combinations and both PT presets passed the Kalm sweeps with a repeat.
  [Cold F2 activation](RayTracing/docs/lighting-tests.md#f2-cold-start-2026-12-30)
  fell from 6.59–6.85 s to 3.40–3.73 s in RT. Kalm door flashes, forest entry fallback
  and performance remain open. See the roadmap for release criteria.
- Local preflight passed. The final GPU validation passed 22 available tests, with 28
  missing captures skipped. Retain the crowded-light eye test threshold and follow up
  the intermittent miss. One forest film hit the known rig fault on exit at
  `exe+0xb58879`. Recovery restored saves and settings. See [shutdown notes](docs/one-addon.md#the-game-that-does-not-close-2026-12-24).

## Shoreline fade preview (2026-12-29)

Private ZIP `dist/FF7RebirthModsLighting-v0.1.3-shoreline-local.zip`
(8dfb8200577d87e4), tested add-on 7f466ef50ad50d97. Keep 0.1.2 installed.
Traced water blends into the underlying scene over the last 16 cm along
the view ray. See [matched Costa checks](RayTracing/docs/lighting-tests.md#shoreline-fade-2026-12-29)
and local captures/shore-fade/before-after.png and shoreline.mp4.
Test on river banks and measure cost before release.

## Water stability preview (2026-12-29, superseded)

Private `dist/FF7RebirthModsLighting-v0.1.3-water-stability-local.zip`
(11cfe6c9f048a105), tested add-on aa745b9fbbf49dea. Leave 0.1.2 installed.
Static hits match a local plane in a world cell so a new mesh record can
reuse recent samples. No screen colour or inline SSR required while tracing.
See [the turns](RayTracing/docs/lighting-tests.md#water-reflection-stability-2026-12-29),
captures/water-plane/comparison.mp4 and captures/water-coverage/coverage.png.
Improved the worst cliff jump across two PT runs. The difference varies
with the turn. [Costa shallows](RayTracing/docs/lighting-tests.md#costa-shallows-2026-12-29)
checked on the beach in Chapter 7. The hard boundary also appears under
original lighting. Local captures/costa-sand/shoreline.mp4 and waterline.png.
Consider a separate depth fade trial. Longer crossings remain open.
The drive stalled on long recordings. Use the short coverage sequence.

## Water material preview (2026-12-29, superseded)

Private ZIP `dist/FF7RebirthModsLighting-v0.1.3-water-material-local.zip`,
ZIP hash prefix 1bb4c1b511a1af60, tested add-on 5613f030926770c7.
Mirror rays reuse recent diffuse colour
and normals from static surfaces in 16 cm world cells. No projected
scene colour on the normal path. Unseen geometry keeps the existing
hit shader. The game still handles transmission and refraction.

See [motion and cost](RayTracing/docs/lighting-tests.md#water-material-reuse-2026-12-29)
and captures/water-finish/previous-vs-cache.mp4. The frozen-cache turn retained
rock texture. Live updates are still less steady than the previous preview
on the cliff. Repeat frozen controls and track replacements before release.
The ship experiment stays separate. Leave 0.1.2 installed for play.

## Water optics preview (2026-12-29, superseded)

Private ZIP `dist/FF7RebirthModsLighting-v0.1.3-water-optics-local.zip`
(2b0c447d893cfbd9), tested add-on aca6f5bb14504c73. The two water materials
use mirror rays instead of the stretched cubemap direction. No inline SSR
contribution when tracing works. For detail, each hit checks four neighbours
against depth. Underwater colour and refraction stay with the game.

See [river measurements](RayTracing/docs/lighting-tests.md#mirror-rays-on-water-2026-12-29),
captures/water-optics/comparison.mp4 and captures/water-coast/transmission.png.
The left cliff and the outcrop flicker less. The screen edge and the smoother
light on hidden facets remain sensitive. Check the ship and frame cost before
a release. Leave 0.1.2 installed for play.

## Private traced water preview (2026-12-29, superseded)

Commit 50990ee drops both inline SSR on water misses and projected
screen colour on ray hits while tracing works. The old paths remain for captures.
The [river replay](RayTracing/docs/lighting-tests.md#water-without-screen-reflections-2026-12-29-historical-preview-50990ee)
found a loss of detail and larger brightness changes when removing projected
colour. For release, try keeping only depth-checked hit detail (capture_test 8192)
against a foreground occluder before choosing. Keep the preview private.

`dist/FF7RebirthModsLighting-v0.1.3-traced-water-local.zip` (69722b0243f01415)
contains the tested add-on 9b19282ec614e117. See captures/trace-preview for
comparison.mp4, rock460.png and rock1180.png. Restored the installed 0.1.2,
personal settings and saves after testing.

## Path tracing by default (2026-12-29)

**Private lighting 0.1.3** starts in Path tracing, Performance. The user wants RT water
only with Reflections. The independent water preview is retired. Its `RtWater` key
is ignored. PT includes water. Switching to RT starts with shadows and AO unless
the player has other saved choices.

`dist/FF7RebirthModsLighting-v0.1.3-local.zip` (SHA-256 prefix `49e89e531fd69152`)
contains the tested add-on `b7509cf7189f9ed0`. Compared with 0.1.2 only the add-on,
guide and INI changed. The sole INI change is `LightingMode=2`. Existing explicit
modes, presets and Enabled remain in effect. A missing mode, including in the
personal INI, now selects PT. To stay in RT set `LightingMode=1`.

The Costa promenade replay in `captures/pt-default` started in PT Performance
with no mode key. In complete reporting intervals the two RT checks with
Reflections off traced 0/82 and 0/82 water draws. Reflections on traced 72/72.
Restoring the original mode returned to PT. Game closed, saves verified and
the personal INI and installed 0.1.2 add-on restored. No public release.

## Main menu lighting (2026-12-29)

**Installed for play.** Keep the private lighting 0.1.2 add-on (`346cdd07886a8f79`) and the
existing personal INI (`31b954e50eb6516e`) after tests. This build includes the 0.1.1 hair shadows.
It fixes the [bright ring on Cloud's clothes](RayTracing/docs/recon.md#the-circle-beside-clouds-sword-in-the-main-menu-2026-12-29)
when path tracing mistook a glow on the blade for a point light. The 4K comparisons, lamp logs
and installed profile check are in `captures/hip-light/`. Use `repeat_pt` and `check_pt` for the
comparison. The first cold run (`fixed_pt`) finished capture before startup and was excluded.
The final launch (`installed`) used the unchanged playing profile with Adaptive FG, shadows and
150 cm AO. The game closed with the INI, graphics settings and saves identical to the originals.

`dist/FF7RebirthModsLighting-v0.1.2-local.zip` (`c90d114cfa280f01`, SHA-256 prefixes throughout)
differs from both previous lighting ZIPs only in the add-on and install guide. The 0.1.0 rollback
copy and instructions are in `Backups/FF7Rebirth/2026-12-29-before-lighting-v0.1.2-menu/`.
Keep the existing frame generation settings described below. No public release.

## Hair shadows in sunlight (2026-12-29)

**Included in 0.1.2.** The previous package was `dist/FF7RebirthModsLighting-v0.1.1-local.zip`
(SHA-256 prefix `8ff8d1f88f55dd70`). It includes the [hair shadow change](RayTracing/docs/recon.md#hair-under-our-lights-2026-12-24)
in `df21021`. Sunlight on skin and eyes now follows the opacity of the hair it crosses. The difference
in Chapter 7 was clear with path tracing and small with shadows and AO. The 4K comparisons and debug
run under `captures/hair/suncheck/` used frame generation off.

The [0.1.1 package](tools/README.md#build-verification--deployment) uses the exact filmed add-on
(`818389ae3f8c060b`) from the trial ZIP `FF7RebirthModsLighting-v0.1.0-hair-local.zip`. Only the add-on
and [install guide](RayTracing/docs/setup.txt) differ from lighting 0.1.0. When upgrading from that ZIP,
keep the existing INI and support folder. The archive passed the package check and offline loads with
the shipped, previous, personal and pre-Adaptive profiles. No INI writes.

A Chapter 12 check with the extracted add-on and the playing profile ran 4K Ray Reconstruction and
Adaptive FG. All ten multiplier requests succeeded, with all 1,482 reported sun draws covered. No
errors or new warning types compared with 0.1.0. The game closed normally. The original 0.1.0
installation, INI and saves matched their pre-test hashes. This was a compatibility check only.
Log in `captures/hair/suncheck/lighting-0.1.1/ReShade.log`.

## Dynamic DLSS Frame Generation (2026-12-29)

**Approved for lighting v0.1** (2026-12-29). Include Adaptive as an opt-in [Frame Limit
option](FrameLimit/README.md#dynamic-dlss-frame-generation) with a 25% generated frame value.
Keep the game's FG switch and the limiter on for either automatic mode. Fresh installs use
`DynamicFG=0` (Game setting) and `DynamicVSync=0`. Existing `DynamicFG=1` selects NVIDIA Dynamic.
Describe v0.1 as playable with known issues. The package remains private.

The 0.1.0 package is `dist/FF7RebirthModsLighting-v0.1.0-local.zip` (SHA-256 prefix
`aa15d8c3de4190a6`). The ZIP preserves the exact add-on from the flights below even after
the build directory was rebuilt. ReShade shows the shared
Combined version 0.3.0. [Build and check the lighting ZIP](tools/README.md) with `-Lighting`.
Offline loads of the extracted ZIP checked all six parts, an old profile with no FG keys,
the shipping defaults, NVIDIA Dynamic and Adaptive with default and custom weights. No INI
rewrites. The normal five-part archive remains separate.

**Previous installation on 2026-12-29.** Lighting 0.1.0 used add-on `1ca4d3cd8307c036`
and personal INI `31b954e50eb6516e`. The settings carry over to 0.1.2.
DLSS Frame Generation is on in the game's graphics options. The personal profile selects
Adaptive at 25% without a VSync request. It retains the 237 limit (216 with Adaptive at 240 Hz),
shadows and AO at 150 cm, RR Auto and the player's key bindings. The five-part build, INI
and graphics settings are backed up with instructions in
`Backups/FF7Rebirth/2026-12-29-before-lighting-v0.1-adaptive/UNDO.txt`.
For FG-off comparisons, temporarily stage that backup's `Graphics/ff7rebirthdevice.sav` with
the game closed and restore the player's current device settings afterward.

The Chapter 12 installation check used the actual playing profile. Frame Limit counted 3×,
4×, 5× and 6×, with brief 1× periods at cuts. RR ran at 4K Performance and Reflex reported
G-SYNC active. The game closed normally and the post-install file and save hashes matched.
Local log in `captures/rooms/real/dynamic/installed-20261229-161856/`.

**Adaptive** (`DynamicFG=2`) compares 1× through the maximum the driver reports, up to 6×.
`GeneratedFrameWeight=25` is the starting preference, adjustable in the overlay. The controller
in `FrameLimit/src/adaptive_fg.hpp` estimates the cost of each multiplier and scores rendered
frames plus a fraction of the extra displayed frames. It uses NVAPI GPU and interpolation times
where available to see past the limiter. After a change it skips one window. A gain below 0.5%
normally keeps the current multiplier, below 2.5% needs four quarter-second votes, and larger
gains need two. The game lighting, RT and PT share this policy. In the first flight the 3× to
2× switch reversed within a second. Correcting the estimate during pacing and waiting on close
calls addressed this. A 226 FPS ceiling in RT still put 24 display intervals into 99.77 ms.
Reflex now leaves 10% headroom in Adaptive (216 at 240 Hz), subject to a lower user limit.

To repeat a run with a new output folder, use the test harness below with `DynamicFG=2`,
`Limit=237` and `--seconds 46`. The local harness accepts e.g.
`python captures/rooms/real/dynamic/replay-tools/longer.py NEW_NAME 0 game 237 2` for one
whole run. Substitute `rt` or `pt` for `game`. It backs up and stages the FG device setting and
restores the original installation, settings and saves. With `LogStats=1` the Frame Limit log
includes observations and the pending vote. Only the DLSS-FG lines report accepted requests.
The in-game setting still has to be on. No driver override is needed.

**Final Adaptive runs.** The same lighting build (`1ca4d3cd8307c036`) ran three separate
47-second flights with the 25% weight and a 216 FPS Reflex limit. The local captures are
`adaptiveGame216`, `adaptiveRt216` and `adaptivePt216`. From the repository root run
`python captures/rooms/real/dynamic/verify_adaptive.py adaptiveGame216 adaptiveRt216 adaptivePt216`.
See [the measurements](FrameLimit/README.md#chapter-12-flight-with-dynamic-generation) and
`adaptive-flights.png` from `plot_adaptive.py` beside the captures. These tests used INI settings
and PresentMon. They did not check the slider by hand or capture video. The harness restored
the installed non-lighting build, settings and saves after each flight.

For the original lighting, compare the first 46 aligned seconds with `game100` using
`replacement_share.py` as described below. With Adaptive, generated frames replacing lost
renders accounted for 7.7% of displayed frames, down from 12.3% with the 192 target. Mean
rendered / displayed FPS went from 88.9 / 184.3 to 101.2 / 160.3. The 25% score rose from
112.8 to 116.0 against 111.8 at 1×. With FG fully off (`native`, 39 shared seconds) the score
was 117.7 against Adaptive's 117.1. Treat that small difference as inconclusive.

**NVIDIA Dynamic** leaves the multiplier under Streamline's control. The player prefers 100 rendered
FPS over 72 rendered plus 72 generated. This mode asks for 100 FPS and uses a separate Reflex limit
of 75% of refresh up to 144 FPS.
In the Chapter 12 flight with the game's lighting this gave 112.7 FPS at 1× (`prefer`), against
117.1 with FG off (`native`) and 72 rendered at the old 144 target (`light`). The trial log in
`prefer` prints only the Reflex limit. Later builds print both values.
Keep VSync a separate choice. The local runtime reported dynamic support but no application VSync
support. See [the hooks and tests](NpcMotion/docs/dlss-models.md#dynamic-frame-generation-2026-12-29).

**240 Hz comparison, original game lighting.** These were temporary test builds. Each row is one
47-second Chapter 12 flight at 4K HDR, DLSS Performance, RTX 5070 Ti, G-SYNC active. The mod's
defaults are unchanged. The mod never edits driver profiles.

| Local capture | Requested target / Reflex limit | Driver VSync | Mean rendered FPS | Mean displayed FPS |
| --- | --- | --- | ---: | ---: |
| `auto120cap226` | 120 / 226 | Off | 107.3 | 125.9 |
| `auto192cap226` | 192 / 226 | Off | 88.8 | 183.9 |
| `auto240driverOff` | 240 / 240 | Off | 75.8 | 230.1 |
| `auto240driverOn` | 240 / 240 | On | 61.3 | 218.7 |

The 192 FPS target (80% of refresh) spent 84% of the flight at 2×, 13% at 3× and 3% at 1×.
It returned to 2× after about six seconds at 3×. Displayed FPS peaked at 223 over one second
and 240 over 100 ms. In the same stretch that held 120 FPS at 1× with the 120 target, the 192
target gave 95 rendered and 190 displayed. The local `plot_target_192.py` and
`compare_target_rates.py` align runs by GPU work at five cuts.

[Streamline](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md#63-enabling-dynamic-multi-frame-generation)
chooses its own target near refresh with VSync. The driver confirmed VSync in the last run.
Output usually settled near 225 FPS, with 4× for 69% of the run. A shot that ran at 120 FPS at 1×
then rendered 56 FPS. PresentMon cannot confirm visible tearing. Both per-game profiles were
restored and checked after the approved comparison. See [the profile lookup note](docs/harness-issues.md).
The chart and its script are `vsync-flight.png` and `plot_vsync.py` in the local capture folder below.

**How to judge generation.** The player prefers a new real frame to a generated one, and a
generated frame to a repeated image. Both lost renders and missed opportunities for smoothness
matter. Keep refresh headroom as a separate constraint.

The default Adaptive score gives each new rendered frame 1, a generated frame 0.25 and a repeated
image 0. The weight reflects a preference. Do not deduct lost renders again.
In the local `frame_value.py` comparison of 1× with
the 192 target, 2× wins above a weight of 0.226 in the 113.5 FPS shot, but needs 0.263 in
the 120.1 FPS shot. At 0.25 the 120 and 192 targets score within one point per second across
46 seconds. Avoid switching for a narrow advantage.

The player counts generated frames that replace lost renders as waste.
If 100 FPS becomes 72 rendered plus 72 generated, 28 of the 144 displayed frames (19.4%) replace
lost renders. Compare the gain in displayed FPS alongside that share. In each aligned half second
count the shortfall from 1×, bounded between zero and the generated count. Sum those counts and
divide by total displayed frames. PresentMon cannot identify
which generated frames the player missed.

Against `game100` at 1× over 46 shared seconds, the estimated shares were 3.0% at 120, 12.6% at
144 (`auto144cap226`), 12.3% at 192, 15.6% at 240 and 22.8% at 240 with driver VSync. The first
three used a 226 FPS Reflex limit. The ordering held against `native` (FG off, 39 shared seconds)
and with 250 ms and 1 s bins. Treat 144 and 192 as close given one run each. Local analysis
`replacement_share.py` sits beside the captures. The 5× and 6× tracing samples have different
limits or little time in common, so they cannot isolate the cost of the sixth frame.

Local Chapter 12 runs are in `captures/rooms/real/dynamic/`. For a repeat, stage
`build/test_saves/fg_2x.device` as in `NpcMotion/tools/nvidia_files_session.py` with the game closed,
keeping a backup. Use the combined lighting build with `tools/compare_film.py record OUT pt flight
--seconds 39 --unfilmed --ini LampLog=0 FrameLimit/DynamicFG=1 FrameLimit/LogStats=1 FrameLimit/Limit=237`.
Repeat separately for RT. Restore the device file after each close along with the rest of the session.
Use PresentMon display times (QPC plus MsUntilDisplayed). Presents come in groups with generation.
The `reflex`, `light` and `prefer` trials hit the documented Chapter 12 shutdown fault after recording
(exe+0xb58879 or exe+0xb5880c). The harness restored and checked saves and installed files each time.
For longer trials use `--seconds 46` to close at a different point in the scene.

## Chapter 14 helicopter window (2026-12-29)

The user pointed out coarse moving grain on the ceiling and walls as the camera approaches Rufus. A straight
path tracing run reproduced it. The fix is in the lighting development build. Read [the diagnosis and GPU
test](RayTracing/docs/recon.md#grain-through-the-helicopter-window-2026-12-29) and [how lamps travel with the
vehicle](RayTracing/docs/recon.md#lamps-on-a-moving-vehicle-2026-12-29).

**Checked in motion.** Separate whole runs for the game, RT and PT, then RT and PT again with the changes.
The local films are in `captures/rooms/real/heli_video/`. Before and after clips are `pt-window.mp4` and
`rt-window.mp4`. The runs used 4K screen capture at 60 Hz with the same gain of 3. Each score below is the
95th percentile of the change in fine detail between distinct frames after following the motion, in 8-bit
video luma levels. Lower is steadier. Both panels must stay at or below one level. The earlier limit of two
missed visible noise above the rear window when testing a cheaper version with two diffuse rays.

| Run | Ceiling | Wall over rear window |
| --- | ---: | ---: |
| PT before (`pt`) | 3.99 | 1.12 |
| PT after (`pt_final`) | 0.51 | 0.52 |
| RT before (`rt`) | 1.10 | 0.56 |
| RT after (`rt_final`) | 0.51 | 0.55 |

Tracking alone made the speckles worse in both modes. The lighting changes belong together. The repaired
ceiling is a little darker (median luma about 69 against 76). The frames after the next cut to Rufus still
have a brief change on the dark wall. Check those separately from the approach to the window.

The fast checks, all 22 available GPU tests with validation and all 64 guided replay cases passed.
The GPU suite skips 28 cases whose original captures are gone. The stored text baseline predates the
sky and blur changes. Fifteen reports matched, two were new and five changed, including the added
lamp tests. The new half-covered lamp test measures 50.6% visibility over 8,192 samples.

**Cost of the four-ray version.** Eight unfilmed Chapter 14 runs on the RTX 5070 Ti with 4K HDR output,
DLSS Performance and Ray Reconstruction. Each mode ran twice per build, in old, new, new, old order.
PresentMon reported hardware-composed independent flip throughout. Each interval is relative to the cut
to Rufus. Each number is the mean frame time in milliseconds across the two runs. The 0.5 ms goal is
still open. The difference after the cut is within the spread of the repeat runs.

| Interval | PT before | PT after | RT before | RT after |
| --- | ---: | ---: | ---: | ---: |
| Window, 3.25 to 1.25 s before | 17.50 | 19.44 | 17.41 | 19.43 |
| Approach, 9 to 0.25 s before | 13.57 | 14.44 | 13.46 | 14.31 |
| Close-up, 0.25 to 3.6 s after | 18.09 | 18.10 | 18.06 | 18.03 |
| Opening, 20 s before to 5 s after | 15.98 | 16.61 | 15.92 | 16.53 |

Local results are under `captures/rooms/real/heli_video/times/` with the timing summary in
`../checks/timing.txt`. The old build is `37875ce1e1f044fa`, the four-ray build `2d3f6ef1269fe60f`.
For timings use `compare_film.py record` with `--seconds 31 --unfilmed --ini LampLog=0`, anchor the
intervals to Ray Reconstruction's cut in the log and use `checked_times` to check the presentation clock.
Two diffuse rays on moving surfaces left the PT ceiling at 0.56 but the wall at 1.48. The grain above the
rear window was easy to see. Keep four for now. Try narrowing where the extra rays go, measuring both
panels again and also the cost on the outside of the vehicle.

**Repeat the check.** Use `private/rooms-session/run.py` with fresh output folders for `heli_video_pt` and
`heli_video_rt`. Its sessions take about 2½ minutes each, put the combined lighting build in for each run,
and put the game, settings and saves back. After an interruption use `python private/rooms-session/run.py --restore`.
Never switch modes during a cutscene comparison. Inspect the whole picture in motion at native size, including
walls and ceilings. For example, from the repository root:

```powershell
python tools/moving_grain.py captures/rooms/real/heli_video/pt_final --helicopter
python tools/moving_grain.py captures/rooms/real/heli_video/rt_final --helicopter
```

Add `--start 20 --end 26` for the window alone. Inspect reported peaks at full resolution. Chapter titles,
subtitle changes, moving strands and specular highlights can all score high. The camera cut anchors the check.
For future diagnostics, `gi=0` and `reflections=0` leave those passes on in path tracing
(`Profile::Uses` in `RayTracing/src/lighting_profile.hpp`). Use shader diagnostics to isolate contributions there.

**The user's standing words that bear on this,** said to Claude and kept in its own notes until now:
- On the screen: "Yes, you never have to ask. I deliberately leave my computer and screen unused while you're working."
  (2026-12-28.) Check first that no game of theirs runs and that nobody has just used the mouse or keyboard. The game that
  you start, you close: "If you want it closed, close it yourself." A run that is stopped halfway leaves the test build in:
  `run.py --restore`.
- On the light: a source may be stronger than the game's value if a real one would be, nothing is lit without a physical
  reason, and the artists' bake is used for nothing. **Older pages say otherwise** (`RayTracing/docs/plan.md`, parts of
  `recon.md` before 2026-12-27, the trail in `private/claude-notes/`): "the bake for level" is withdrawn.
- On faults: one that the user finds first gets a check of its own, so that it cannot pass again.
- On reports: in the chat, in plain words, one recommendation, and never one that sends them to play or compare.
- No Esc from a script while Claude's desktop app is open: it takes any Esc as its Stop and ends its session.

**Traps of the last day.**
- `tools/chapter_tour.py grain` and `dots` score single pictures and passed `heli2`. Use `tools/moving_grain.py`
  on the videos for changes between pictures.
- Three raw 4K frames a moment for 44 moments once broke off: "the drive did not keep up". Two a moment, or video.
- `captures/rooms/real/` has tens of GB of raw films. Those of a scene that is done can go.

**Earlier on 2026-12-29:** daylight as under a real sky; the game's motion blur after Ray Reconstruction, with
weights of our own (Cloud's noise in Chapter 10); the helicopter's blue light gone; an add-on that ends the game when it
crashes in its own shutdown. **Not checked:** the closing fix in the game itself (no crash has come since); Chapter 1's
opening and night skies under the new sky, offline only; a screen without HDR; and one frame of Chapter 9 (`last/09`,
`r05_pt`) has short stripes at the edge of a windscreen that rushes past the camera.

**Before the v0.1 install** the game used the five-part build (add-on `71bab16ae356e3bd`, INI `d6525ede1108c68b`, the first
16 digits of their SHA-256). At this earlier checkpoint the lighting build was
`build/CombinedLighting/FF7RebirthMods.addon64` (`c15157652005a51d`, built from `0b3a893`).
The final recordings used `2be82c9ff56b1a1b` before the C++ formatter ran. The embedded shader bytecode
matches across the filmed, timed and rebuilt four-ray versions.

## The short version

- **What this is:** our FINAL FANTASY VII REBIRTH (PC) mods, built from the game itself, public SDKs and libraries, never
  as patches to anyone else's mod. Six ReShade add-on parts ship as one, `FF7RebirthMods.addon64` (`Combined/`): ray
  tracing and path tracing of the game's own scene (`RayTracing/`), cleaned up by DLSS Ray Reconstruction (RR), which NPC
  Motion runs; NPC motion vectors and DLSS settings (`NpcMotion/`); soft hair and undithered foliage
  (`VegetationAndHairFix/`); 16x filtering (`Anisotropic/`); a limit on shown frames (`FrameLimit/`); no long frames while
  the game streams (`StreamingFix/`). `TextureUpscaler/` (Python) stands apart.
- **Since 2026-12-27 the release has no lighting.** `FF7RebirthMods` is five parts, `FF7RebirthModsLighting` all six
  (`Combined/CMakeLists.txt`). "If the lighting isn't way better in exchange for a way lower frame rate, then what
  we're providing isn't useful." What this page says of the lighting is about the second build.
- **Hair is blended in layers since 2026-12-27** ([how and how good](VegetationAndHairFix/docs/layered-hair.md)): measured
  against a grainless reference in the game's lighting and in both of ours. Its light is
  kept steady from frame to frame since the same day (the user saw it flicker). Open: a little more flicker than the
  game's in the dark, 0.5 to 0.8 ms in a crowd, and a few flecks of the ribbon's colour in Aerith's hair. The pale rim
  on hair in front of glass is gone (`Finish`), and sunlight on moving hair is no longer crumbly or in squares.
  Installed 2026-12-29 (`cde2964`: `a78e48a` and the crash fix).
- **Combined 0.3.0 is private.** "I'm not ready to launch yet" (2026-12-25). Until the user says so nothing goes
  public: no version tag, no Nexus edit, no post. The steps for that day
  are in [docs/one-addon.md](docs/one-addon.md), step 5.
- **Everything is on `main` and pushed.** No other branch, no stash. Three shelved experiments are patches in
  `docs/shelved/` (`docs/history.md` says how to bring one back).
- **Checked in the lighting build** on 2026-12-29, the helicopter window above. The release remains unchanged.

## What the last night changed (2026-12-26)

The user asked two things.

1. **Why 160 fps without mods fell to 120 with ours and no lighting.** It was ours. In the Chapter 12 flight the game
   alone runs at 165; with everything loaded and the lighting off it ran at 101 and now runs at **155**. At rest in Kalm:
   150 alone, 130 before, **143 to 145 now**. The causes: the newer DLSS model we chose by default (1.5 ms a frame), RR
   that stayed on with the lighting off (3.5 ms), a crash diagnostic left on (0.35 ms), and work per draw on the processor.
   The game's own DLSS model was the default for a day (NVIDIA's recommended one again since 2026-12-27), F2
   gives the game its own DLSS back, and the crash report is free and ships on. `NpcMotion/docs/recon.md`, "CPU cost".
2. **Why full ray tracing costs as much as path tracing.** Of about 17.7 ms a frame both share 12 (the game 6, RR 4,
   keeping the traced scene 1.5, probes 0.7); only the last 5 can differ. Our path tracing is cheap for its name (one ray a
   pixel, its hits read a cache), and full ray tracing traces the same bounced light plus shadows of its own. Both went
   from 49 to **55** fps, the default from 71 to **74**. Since those runs two pixels of scenery share a ray in ray
   tracing's Performance setting, about 0.5 ms less there alone. `RayTracing/docs/recon.md`, the sections dated 2026-12-26.

## Command list fixes (2026-12-26)

- Frame generation's HDR UI pass looks up the thread's last bind by list and serial. It holds the native list until
  state is restored and leaves the game's alpha in place if there is no live match. A canceled indirect water draw
  cannot hand its state to the next callback. The native call must match the list, arguments, offset and count.
  `tools/command_list_test.cpp` checks both paths, including destruction on another thread and address reuse.
- The GPU report marks the end of our work on a game's list and on our own. It separates each recording, identifies
  the depth check's scene and trace, and ignores abandoned recordings. With the game closed,
  `RayTracing/build/gpu_crash_test.exe reached` simulates a stop in the final readbacks without removing the device.
  Keep the `reached` argument for compatibility with older builds. The new default is safe too. Only `markers` and
  `dred` deliberately remove the device. Each device now has its own marker buffer and history.
- Tested `3c2c28b` in the game at the Chapter 12 river and on the ship with frame generation at 2x and 4x.
  The bundled Streamline 2.8 skips the 8-bit UI pass. With the game closed, `build/NpcMotion/fg_ui_alpha_test.exe`
  runs that same pass on D3D12 and checks both the image and the handling of retired command lists.
- NPC Motion's descriptor mirror now asks ReShade for the destination on each new copy range. Reused indices and
  scratch heaps taking a visible heap's address both failed under the previous cache. See `NpcMotion/docs/recon.md`.
- The water hook leaves a forwarding entry valid for a later overlay even after our DLL unloads. Frame Limit
  also leaves a later overlay's slot alone. The regression actually unloads a test DLL (`method_hook_test`).

## Follow-up on 2026-12-26

- Tested `5efad7b` at the river and on the ship, then `ea89d84` (backup tag `key-labels`).
  The NPC Motion panel shows the RR library and the preset requested at feature creation. Checked the panel, F2 and
  the expanded diagnostics in Kalm. Keep RR on Auto (F on 310.9.16), the game's SR for speed when lighting is off,
  or SR Auto for quality. See [setup](Combined/INSTALL.txt) and [measurements](NpcMotion/docs/dlss-models.md).
  No NVIDIA library or driver change. Save files and settings verified after each session.
- Preserve a tested DLL through packaging with `-TestedAddonSha256` and the hash recorded before testing.
- Rechecked RR Auto, D, E and F on 310.9.16 with `rr_test`. The pinned SDK fetch now verifies SHA-256,
  reuses matching files and retries after a transient failure. A local server tests recovery on CI.
- `tools/chapter_tour.py opening` records a chapter's first cuts. Use `cuts` to verify the shot before `specks`.
  One startup failed on a buffer creation worker before RR started. Cause unknown. Session tools now check
  Unreal's fatal report for this process and avoid sending keys to a disabled game window.
- The user welcomes measured improvements to the game itself. The [two CPU traces](StreamingFix/docs/recon.md)
  separate the allocator stall our fix already handles from two repeatable spikes. Check a proposed engine change
  against the all-off control, FPS, late scenery and image quality. Keep implementations independent.

## Water shaders at the first Chapter 12 transition (2026-12-26)

The [extra hitch](RayTracing/docs/recon.md#water-at-the-first-flight-transition-2026-12-26)
came from two water shaders in our lighting part. The new worker cut the worst frame in this
fade from 63.5 to 31.5 ms with lighting off, 75.6 to 46.5 ms with PT (medians of three
alternating pairs per mode). All three pipeline pairs were ready and none refused in three
PT flights and one RT flight on the change. In a 4K PT recording both new pairs finished
during the dark part of the fade. A new shader can still use the game's reflections briefly.
Use `tools/flight_hitches.py --opening` on `captures/compare/water_first/game_new1` etc.
For CPU samples and film timing see `private/first-flight/`. The underlying simulation
still runs unchanged. All four F2 presses in Kalm passed, starting with PT switched off.
The paired water patch matched both independent outputs byte for byte. All 19 available GPU
tests passed, 30 lacked fixtures and the same six reports differed from the text baseline.
The installed DLL, INI and saves are back as before.

**The speed table (2026-12-27).** (`edc8da8` is installed since: the mist, not flown yet.) All 14 unfilmed flights of `2727c41` passed
(`captures/compare/fixed_2727c41`, both passes in opposite orders). The guide, release notes, status and local drafts show
its figures. Check them with `python tools/flight_table.py captures/compare/fixed_2727c41 --check-rr --check-docs`.
`private/first-flight/batch.ps1` flies such a set. The measured DLL is `build/scratch-turns/2727c41.addon64`, the private
package `dist/FF7RebirthMods-v0.3.0-2727c41-checked.zip`.

**The builds before it flickered in cutscenes,** from `060811f` to `086e22d`. The people were missing from our scene in 11-16%
of the frames, which kept the game's light ([cause and fix](RayTracing/docs/recon.md#people-missing-from-every-second-frame-2026-12-26)).
Their speeds looked 2 fps better for it. Their zips are in `dist/flickers-do-not-ship/`. The flight check refuses their
flights now, so `flight_table.py` no longer reads the older sets.

## Open

0. **The lighting has a new goal** (2026-12-27, evening). The user wants path tracing and ray tracing released after all:
   "maybe we should just make the lighting accurate, not try to match the artist's bake", then "our goal: making the game
   look like it was designed around path tracing / ray tracing". So every lamp, fire, window and glowing thing lights what
   is near it, as strongly as it really would. The user's rulings of 2026-12-28 stand at the top of
   [the look](RayTracing/docs/look.md): no light without a source, and nothing by the artists' bake. That page has the
   rules, the checks and what each came to in the game, and what is open;
   [recon](RayTracing/docs/recon.md#light-from-real-sources-alone-2026-12-28) says how it is made. The films behind it are
   made by `private/rooms-session/run.py` (this PC only; `--check` first): it puts the lighting's build in, films the
   rooms, the flight, the buggy and the mine in several lights and puts everything back. With `tour2` to `tour14` it does
   the same to a chapter's opening. All thirteen were filmed on 2026-12-28: no crash, and both modes look alike. The user
   found unsteady light in Cosmo Canyon's inn on 2026-12-29 (`build/test_saves/cosmo_inn.sav`, this PC only; the user made
   it). Cured the same night, in the development build alone: the
   [patches of light that came and went](RayTracing/docs/recon.md#light-that-came-and-went-2026-12-29), the candles that lit
   the rocks like lamps ([rule 2](RayTracing/docs/look.md)), the specks on shaded stone in ray tracing, and the
   [sparks along hair](VegetationAndHairFix/docs/layered-hair.md#sparks-before-ray-traced-light-2026-12-29) (not installed).
   The same night: caves and halls lit by lamps are shown as an eye used to them sees them, a sky behind clouds has its
   real light, and rain, a night drive and a battle in Chapter 1 were filmed, in both modes, and look right.
   Later on 2026-12-29: outdoor shade is as dark as under a real sky, twice as dark as before
   ([how](RayTracing/docs/recon.md#daylight-against-a-real-sky-2026-12-29)); the grain on people who move, which the user saw on
   Cloud in Chapter 10's plane, is gone (the game's motion blur runs after Ray Reconstruction now); reflections show things
   lit as they are. `tools/chapter_tour.py grain` and `faces` check whole films at full size.
   **Next** for the look: a campfire by night ([Open](RayTracing/docs/look.md#open)); then its cost.
   **All lamps in one pass** (the user's idea, after Unreal's MegaLights; 2026-12-28): ray tracing uses path tracing's
   pass now, and both pick lamps by lists of those seen a moment ago. In Chapter 11's forest, the costliest place filmed,
   ray tracing went from 34.5 to 31.5 ms a frame with the same light; with many lamps the grain is far less;
   [the numbers](RayTracing/docs/recon.md#one-pass-for-all-lamps-by-lists-of-those-seen-2026-12-28). The old ways are gone.
   **Bounced light reused between pixels and frames** (ReSTIR PT with NVIDIA's settings; 2026-12-29): tried on the saved
   scenes and dropped. At places newly seen, where noise shows, it flickers as much as plain rays or more, and with the
   camera still there is nothing to win ([the numbers](RayTracing/docs/recon.md#reused-samples-of-the-bounced-light-2026-12-29)).
   **The rare crash at the start is found and fixed** (2026-12-28): a fault of the engine's own, not Streaming Fix's,
   which prevents it now (`QueueListFix`; [the evidence](StreamingFix/docs/recon.md#the-crash-at-the-start-2026-12-28)).
   In the release's build, installed 2026-12-29 (`cde2964`).
   **It is out of the release until then.** The user, earlier that day: "for someone to take such a performance hit,
   there has to be a real benefit to how good the game looks". It comes back only if scenes turn up where a first-time viewer picks
   ours at once, at a cost they would pay (the default runs at 76.5 of 161.5 FPS). [The wide sheen of Chapter 3's stones](RayTracing/docs/recon.md#the-games-mist-2026-12-27) and
   polish that only brings ours nearer to the game's are dropped.
   **The release without it** (`captures/compare/no_lighting`, the Chapter 12 flight, two runs each): 164.8 FPS with the
   Frame Limit alone, 160.9 with the five fixes and the game's DLSS model E, 141.5 with K, 130.3 as they come (M). The
   default is NVIDIA's recommended model since then (the user: "Doesn't NVIDIA recommend only presets K-M?"), and the
   guide recommends NVIDIA's newest files, Streamline too (the user, 2026-12-27: "we should adapt to the newest
   version"): with it generated pictures no longer tear the scene around the HUD, and our opacity pass now makes up for
   the way it mixes HDR menus ([DLSS models](NpcMotion/docs/dlss-models.md)). Not looked at with it: battle, SDR, more
   than 2x. Left before a launch: these speeds again (they were timed
   before hair was blended in layers), a picture of a crowd in motion, and which Nexus page it gets ([step 5](docs/one-addon.md)).
   **Looked at** (2026-12-27, films of 2026-12-25, 32 matched stills of those four openings, `captures/compare/verdict/`):
   no still is far better than the game's. Path tracing is a little better by the inn's lamp and on some skin and hair,
   worse on the mine's puddles, and hard to tell apart in daylight. (Matched by likeness, stills only, cutscenes mostly.)
1. **Flight spikes.** [Traced to Bonamik](StreamingFix/docs/recon.md#pre-roll-experiment-2026-12-26).
   Shorter simulation warm-up saves a few ms at the cuts but changes how clothing settles. Keep the
   stock count. Look for repeated work within the simulation if pursuing this. Recheck with
   `python tools/flight_hitches.py captures/engine-flight/check0A/profile`. The probe and 4K
   motion checks are local in `private/bonamik-study/`. Restored the exact installed build.
2. **Chapter 2, fifth cut.** [Broad reflections](RayTracing/docs/recon.md#the-first-frame-in-the-inn-2026-12-26)
   now use all the diffuse samples. PT Quality went from 3,999 to 1,267 flashing floor pixels in the first frame.
   The brightest dots also faded in RT Quality, though more faint dots showed. Performance still uses one ray.
   Local crops, rejected trials and counts in `private/inn-cuts/`.
   [The new probe sampling](RayTracing/docs/recon.md#reducing-the-variation-between-cuts-2026-12-26)
   brought late variation from 8.75% to 6.29% in 128 Kalm replays without adding rays. The four cut cases and
   all 19 available GPU tests passed validation. Thirty old fixtures are missing. Four Chapter 2 recordings
   passed. The rare door jump did not recur in either build. The installed DLL and settings are back as before.
   [Shot 6](RayTracing/docs/recon.md#a-bright-patch-on-hair-at-the-sixth-cut-2026-12-26) looked stable
   with game lighting. The debug split showed most of the light on the hair comes from distant probes.
   The pink flash did not recur in the split. Two sessions hit the known game shutdown faults after recording.
   Restored and verified the DLL, settings and saves. No new renderer installed.
   [Lamp weights](RayTracing/docs/recon.md#weighing-the-first-lamp-samples-after-a-cut-2026-12-26)
   now account for a lamp history shorter than the daylight history. In 96 switches between artificial
   colors on the captured fixtures, 48 → 11 cuts with first-frame outliers. The worst residual was
   0.21% of the old light. With the sixth shot's 24 fixed lamps the first step halved, at a cost
   of 0.16 percentage points of RMS error in frames 16–59. The four standard cut cases and 19 available
   GPU tests passed. See `private/inn-cuts/switch-tests.md`. `LampLog=2` now gives the game's view frame
   and number of changed lamps. Five 4K HDR recordings passed, including a pair at the same view frame.
   Discarded an incomplete recording after a disk write timeout and captured a native-resolution crop.
   The rare pink flash did not recur. All six sessions closed and restored the DLL, settings and saves.
   **Checked private build `e309fe1`** passed 14 unfilmed Chapter 12 flights. The second pass reversed
   the order. Every mean was within 0.26 FPS of the installed build. Its table is
   superseded by `2727c41` above. Restored and verified the installed build, INI and saves.
   The measured binary is in `build/inn-probes/e309fe1.addon64`.
   This verifies RR's loaded 310.9.16 runtime and Auto asking for F on both views. The driver can still
   override that request. Exact hashes and results in `private/inn-cuts/switch-tests.md`.
   **Next** for the occasional hair flash, replay the same probe sampling seed as a problematic
   game view frame and check indirect light and RR separately. Keep both the bright and normal examples.
3. **Never tested:** a whole playthrough, a card with less than 16 GB, another PC.
4. **Where more speed could come from:** rays through hair (in a close-up nearly all of the lamps' shadow cost; opacity
   micromaps through NVAPI would answer them in hardware), building the ray structures on the async compute queue, and
   hooks of our own in place of ReShade's events for the work per draw. Tried and not worth it: `RayTracing/docs/recon.md`,
   "What a lamp costs in a close-up".

## Only on this PC

All of it is git-ignored or outside this folder, because the repository is public or the files are large.

| Where | What |
|---|---|
| `private/` | Claude's own notes on these mods (the sessions' trails, the publishing record, this PC's quirks) and one-off analysis scripts. `private/README.md` lists them. What matters of them is in the docs; search here when a "why" is missing |
| `dist/launch-0.3.0/`, `dist/nexus/` | drafts for the launch: the README pages, Nexus's page, cards |
| `captures/guided-rt/` | 186 GB: the saved frames that the 63 replays read. Keep it |
| `captures/compare/` | films of five scenes in every mode for the launch's videos, and the timed runs |
| `captures/2026-12-13-*`, `captures/*.rdc` | evidence of older findings, named in the docs |
| `build/test_saves/` | saves of places for `tools/game.py` and `tools/drive.py`: Kalm's start, its inn, the mine of Chapter 3, the ship's hall, the Chapter 12 flight and river, a cleared game for Chapter Selection. Never delete `build/` whole |
| `..\README.md` | every project's installs and how to undo them |
| `..\..\Backups\FF7Rebirth\` | every build and INI a session replaced, listed in `install-log.txt` |
| `..\..\Tools\` | RenderDoc 1.47, PresentMon, Ghidra, a Python with numpy, scipy, OpenCV and Pillow (`Python\analysis`) |
| `%USERPROFILE%\.codex\AGENTS.md` | the user's preferences for every project. Codex loads it; another agent should read it |

## This PC

- RTX 5070 Ti (16 GB), a 4K 240 Hz HDR OLED, Windows HDR on. With the monitor off, PresentMon and screen grabs record
  nothing (the timing scripts say so and stop).
- **In the game's folder** (`End\Binaries\Win64`): ReShade 6.9.1 with full add-on support, the dedicated RenoDX HDR add-on
  (game and UI white 203 nits, peak 1000, film grain off) and the [lighting v0.1 installation](#dynamic-dlss-frame-generation-2026-12-29)
  with the personal INI (`SuperResolutionPreset=-1`). All of `StreamlineSubset` is NVIDIA's 2.14.16 with DLSS 310.9.16.
  The older rollback to Streamline 2.8 is in
  `Backups\FF7Rebirth\2026-12-27-before-release-0.3.0-and-streamline-2.14.16\UNDO.txt`.
  SCSKiller, Shader Injector and the texture pack are not installed.
- **Saves:** under `Documents\My Games\FINAL FANTASY VII REBIRTH\Steam\<SteamID>\` (OneDrive syncs Documents). All
  installed saves are the player's, slot 27 (Chapter 5) too. A test save goes in and out through `tools/game.py`.
- **Seeing the HDR screen:** the desktop runs at 150% scaling (a screenshot from a process that is not DPI-aware comes out
  smaller than 3840x2160). ffmpeg's `ddagrab` with `output_fmt=10bit` gives the SDR picture, clipped at 80 nits; `16bit`
  gives scRGB floats (1.0 = 80 nits), which ffmpeg's converters clamp to 0..1, so write `-f rawvideo` `rgbaf16le` and map
  it in numpy (as `tools/noise_session.py` does). Raw frames run near 1 GB/s even cropped to 1080p at 60 fps: record short
  bursts and check frames against their time stamps.
- **Machine traps:** Windows Update's restarts while signed in are off by policy since 2026-12-12; if a night run dies, the
  System log's event 1074 says what restarted the PC. An admin prompt raised while the game is in front never reaches the
  user. RenderDoc's viewer leaves `adb.exe` running, which locks its folder until `adb.exe kill-server`. Move folders with
  an atomic rename (`[IO.Directory]::Move`). Each source file is wholly LF or wholly CRLF: keep what it has (Git Bash's
  `sed` turns CRLF into LF).

## Sessions with the game, in short

The root `CLAUDE.md` holds the rules; `tools/README.md` lists the tools.

- `tools/game.py start [--save FILE] [--title]` launches through Steam and waits for the world; `close` closes only the game
  it started and puts every save back (`close --put-back` after a crash). Leave alone a game the user launched to play.
- `tools/drive.py` loads a save, walks and films by a list of steps; `tools/chapter_tour.py` films a chapter's opening in
  each mode; `tools/cut_film.py` films the shots of Chapter 12's cabin; `tools/compare_film.py` films or times one mode;
  `tools/time_arms.sh` and `tools/rest_times.sh` time a list of them. In the game `tab` opens the map.
- The game takes input only while it is in front, from system input. Bring it forward once and never fight the user for the
  front. `tools/perf_session.py` refuses Esc while Claude's desktop app shows a window (it takes any Esc as its Stop).
- Offline GPU tests (`bash RayTracing/tools/run_tests.sh --gbv`, about 3.5 minutes) and the replays
  (`RayTracing/tools/rdc/replay_capture_set.py`, about 14) need the game closed. One set at a time: each runs four tests at once. Never edit a shell
  script while it runs.
- Pushing `main` builds and tests every package and uploads none. Only a version tag publishes.
- The PC's plain `python` has no numpy. The session tools and the replays switch to the shared one by themselves
  (`tools/shared_python.py`); run the other analysis scripts with `..\..\Tools\Python\analysis\Scripts\python.exe`.
- Papercuts are in `docs/harness-issues.md` (closed ones in `docs/archive/`).

## How the user likes to work

- **Judge it yourself**, from recordings, captures and logs. Don't end a report by asking the user to play, look or
  compare. The light is judged by the path-traced reference and by what is physically so. The artists' bake is used for
  nothing (2026-12-28).
- **Describe what is seen** by brightness, contrast, shape or pattern, never by colour. Check `docs/keys.md` before binding
  a key.
- **Report in the chat, in plain words:** what changed, what was not checked, one recommendation. No summary pages.
- **Fix the cause, before the launch:** "let's make this mod excellent before launch. Do the real fix" (2026-12-10).
- **Allowed without asking:** pushing commits here; installing test builds with `tools/install.ps1` (game closed; it backs
  up) and a line in `..\README.md`; starting and closing the game for tests when the user is not playing; tools the work
  needs. **Asked for each time:** anything public (GitHub releases, Nexus, posts), and any other change to how the user's
  game looks or plays.
