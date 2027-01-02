# Repo-Wide Tools Index (`tools/`)

[Developer guide](../docs/development.md) · [Renderer tools](../RayTracing/docs/map.md) · [Session safety](../CLAUDE.md#working-on-the-game)

## Directory guide

Run commands from the repository root. The main game and session entry points, build checks and installers stay
directly in this folder. Session recovery uses `tools/session_files.py` for staged writes.
`tools/tests/test_session_files.py` interrupts file replacement and recovery using temporary files.

| Directory | Contents |
|---|---|
| [cpu_tools](cpu_tools/) | CPU traces, game symbols, crashes and hangs |
| [inspection](inspection/) | Executable and memory inspection |
| [measurements](measurements/) | Image, lighting, motion and scene analysis |
| [native](native/) | Compiled instrumentation, loading and command-list checks |
| [rdc_scripts](rdc_scripts/) | RenderDoc scripts and capture analysis |
| [tests](tests/) | Offline tests of tools, installation and recovery |
| [ue_export](ue_export/) | Unreal asset export project |

## Find a measurement

| Task | Tools |
|---|---|
| Check continuous lighting and reconstruction | `tools/check_lighting_session.py` checks counters, guide coverage and fallback intervals. Add `--check-shown` for per-window frame generation counts on current builds. `tools/tests/test_lighting_checks.py` exercises the parser and mode sweep settings. |
| Inspect the Chapter 11 forest | `tools/measurements/forest_log.py` summarizes unfilmed runs. |
| Check Chapter 14 generated frames | `tools/measurements/helicopter_fg.py` compares detail within presentation bursts. |
| Check water | `tools/measurements/shoreline.py` measures contact, `tools/measurements/water_cost.py` reports pass cost and `tools/tests/test_shoreline.py` checks the analysis. |
| Check foliage | `tools/measurements/vegetation_depth.py` compares visible and traced depths (use `--native` for paired `CheckVegetation` captures), `tools/measurements/vegetation_motion.py` tracks motion and `tools/tests/test_vegetation.py` tests the measurements. |
| Check hair | `tools/measurements/hair_detail.py` compares a held view with eight opacity cuts in linear light. `tools/tests/test_hair_detail.py` checks the scores and capture validation. |

## Build, Verification & Deployment
- `tools/tests/test_portable.sh` runs the Linux CPU tests for renderer state, NPC motion and vegetation patching without a game installation or GPU.
- `tools/cpu_tests.ps1` supplies local and CI test paths. `tools/native/command_list_test.cpp` checks callback state sent to Streamline and D3D12.
- `tools/tests/test_build.ps1` runs CPU, DXIL and add-on loading checks on each Windows CI build, including the isolated release build.
- `tools/check_fast.ps1` — ~10 s CPU-only pre-flight (lint, contracts, `TextureUpscaler` tests, CPU C++ tests, `load_trace`, static DXIL checks); its last line is the last finished CI run on main (a warning when that failed).
- `tools/check_contracts.py` — Static invariants: include boundaries, INI/key registry, shipping shader hygiene, `common/links.hpp` `static_assert`s, DRED markers, and doc/map hygiene.
- `tools/install.ps1` — Game-closed install of `Combined` (`FF7RebirthMods.addon64`; `-Lighting`: the build with the Ray Tracing part) with timestamped backup and `install-log.txt`.
- `tools/install_files.ps1` stages and verifies each file, backs up existing targets and rolls back failed replacements. `tools/tests/test_install.ps1` checks partial installs and locked destinations in a temporary folder.
- For a measured Combined build, record `(Get-FileHash build/Combined/FF7RebirthMods.addon64).Hash` before testing.
  Pass that original value to both `./tools/install.ps1 -TestedAddonSha256 HASH` and
  `./package.ps1 Combined -Version 0.3.0-local -TestedAddonSha256 HASH`. This verifies the same DLL through install
  and packaging and lets the guide change without recompiling. Recheck independently with
  `./tools/check_combined_package.ps1 -Archive ZIP -AddonSha256 HASH`. Normal packaging still rebuilds.
- For the private lighting candidate, take the hash from `build/CombinedLighting/FF7RebirthMods.addon64` before testing.
  Run `./package.ps1 Combined -Lighting -Version 0.1.3-local -TestedAddonSha256 HASH` and
  `./tools/check_combined_package.ps1 -Lighting -Archive dist/FF7RebirthModsLighting-v0.1.3-local.zip -AddonSha256 HASH`.
  The separate ZIP includes the lighting profile and guide. Its version names the lighting release.
  Both Combined packages check the archived guide against the selected source file. For independent
  verification pass its SHA-256 with `-GuideSha256`. Non-tag CI builds also run
  `./package.ps1 Combined -Lighting -Version 0.0.0-ci`. This archive stays on the runner.
- `tools/tests/test_load_trace.py` — Automated load/unload/INI-migration/coexistence contract suite driven by `tools/native/load_trace.cpp` + `tools/native/load_trace_reshade.cpp`.
- `tools/fetch_dlss_sdk.ps1` — Fetch the pinned DLSS SDK into `third_party/dlss`. Reuses files with matching SHA-256 and verifies all downloads before replacing any. `-BuildOnly` skips the two PDF guides. An explicit override for another version downloads fresh files without pinned hashes.
- `python tools/tests/test_fetch_dlss_sdk.py` — Exercise retries, interrupted downloads, corrupt responses and selective repair against a loopback server made from the pinned SDK.
- `tools/fetch_dxc.ps1` — Fetch the pinned DirectX Shader Compiler into `third_party/dxc`.

## Lighting measurements

For whole-frame timings use `tools/bench_lighting.py FOLDER --replay rt` with the
analysis Python. Other profiles are `game`, `default` (the historical shadows and AO benchmark) and `pt` (the shipping default).
Append `--quality` for Quality. Run each arm at least three times in alternating
order. Leave the display on and the GPU free. The tool records PresentMon without
film, matches the same flight by camera cuts, checks frame order, RR and the expected
passes, then reports frame times. Without `--replay` it rechecks a saved run.
See [the lighting controls](../RayTracing/docs/settings.md).

For an in-game pass check, run `tools/check_lighting_modes.py FOLDER 1 --replay`
then repeat for parts 2 and 3 in their own folders. This requires the Kalm
inn test save and the same graphics settings, with Frame Generation off.
Use `--addon BUILD --device-profile FILE` with `--replay` to try a local build and
a saved graphics profile under the normal restore guards. The sweep disables
dynamic generation and the add-on limiter. Check the log for the actual FG mode.
Each session covers 27 RT combinations, both PT presets and game lighting
at the beginning and end. The three sessions cover all 81 ways to select
off, Performance or Quality on the four effects. Read the saved log again
with the same command without `--replay`. A switch can fall partway through
a report. Discard that report and check every complete window before the
next switch. These counters measure which passes ran. Use the native GPU
replays for differences in sampling and the overlay for UI persistence.

With GI and shadows together, current RT builds handle lamps and sun in
one pass. PT does so at either preset. In this fixed view expect 39 local
draws, one local projection and one sun replaced per pass. Check the separate
shadow passes when GI is off. Under automatic RR the game and all-off controls
stop asking for the skin guide. The last request may cover up to nine more
draws at a switch. The checker also reads older logs from before shared direct lighting.

`tools/check_lighting_key.py FOLDER [--mode default|rt|pt] [--start-off]` checks F2 four times
in Kalm. It accepts the same temporary add-on and device profile as the mode sweeps.
With lighting off the game should have its own DLSS back. With it on, Ray Reconstruction
and the selected lighting passes must return. Time from the RR switch to renderer availability
and then to the first reported scene fit. The four-second gate includes both. A fit report
is a delayed GPU readback, so this measures confirmation time, not the first lit pixel.
Use `--read` with the original mode and initial state to check a saved log.

For a fixed camera use `RayTracing/tools/lighting_compare.py FOLDER rt pt`.
Record three controls named `game_a`, `game_b`, `game_end` around the listed
steps with the add-on's frame capture, no scaling. `--prefix` selects a view
and `--crop X Y X1 Y1` restricts the analysis to an area divisible by 16.
The tool measures the same patches across all arms. Inspect the count and the
repeated controls. A camera move, an animated object or a real change in the
reflection pattern may exclude important surfaces, so check crops and moving
shots too.

Use `tools/measurements/water_motion.py FOLDER --replay` to follow a reflected outcrop
during a turn on the Chapter 12 river. Run again in another folder with
`--repeat` for the alternate order. This needs the local river test save,
analysis Python with OpenCV, default mouse speed, 4K HDR10 and the same
game settings. Each run takes over a fresh game session, records about
6 GB of unscaled crops and closes the game. Without `--replay` the tool
only reads a previous run. See [lighting tests](../RayTracing/docs/lighting-tests.md)
for limits on interpretation.

## Chapter 12 lighting across shots

Run `tools/cabin_sweep.py FOLDER --replay pt` or `--replay rt` with the analysis Python.
Use `--quality` to select Quality, and `--replay game` in a separate folder for a control with
RR still on. The recording uses 1920×1080 frames sampled every fifth present (every ninth
in the control), about 8.5–10.4 GB per flight. Use `--compact` to save 960×540 frames
at intervals of four (Performance), three (Quality) and seven (control), about 3.3–3.7 GB. The camera log anchors the two flights.
For controlled comparisons add `--capture-test 1` on an RT or PT sweep to retain the original
diffuse input, `--capture-test 2` for native reflections or `--capture-test 3` for both. Keep the
same preset and recording rate. See the [capture controls](../RayTracing/docs/settings.md)
for the other comparisons.
Use `tools/cabin_sweep.py TRACED_FOLDER --compare GAME_FOLDER` for matched colour ratios,
brightness and tattoo contrast. Add `--match` for a brightness comparison that tracks
skin and clothing by pattern near each timestamp. It lists skipped poses with low
correlation. Inspect the sampled patches after a change in framing.

The short flash check uses `--replay flashes` for PT or `--replay rt-flashes` for RT.
It records 1,250 consecutive presents at 480×270 (about 650 MB) and checks cuts 14–18
for broad brightness spikes. Repeat a check with `--check-flashes` on the same folder.
At a cut, compare the first frame only with that shot. Test a broad
flash against the next quarter second. Also check the median brightness
step across the central area on three consecutive frames. Flag more than
a quarter stop up or down on frame one if the next change is at most
0.10 stop. This catches overlapping lamps even in a dim cabin. Check
the original recording for moving subjects, black fades and camera timing.
Use `--replay streaming` or `--replay rt-streaming` for a 3,000-frame recording
through cut 26 (about 1.56 GB), followed by ten renderer reports after cut 27.
From cut 19 onwards require a completed base pass decode with a valid dispatch,
zero stale triangles and acceleration structures for all river prefabs.
Add `--approach` for the load transition and the first outdoor cuts too.
The recording starts as soon as the save is selected and includes cuts 4
through 26. Budget 4 GB for 7,650 frames on Performance or 3.4 GB for
6,450 on Quality. Use `--check-streaming --approach` to verify that whole
range. A shorter cabin replay cannot pass the longer check.

The consecutive recordings also check the first frame of each new shot.
Use three frames starting within 15 ms of the cut and spanning at most
100 ms. At 480×270, average 10×10 squares over the centre. Require a third
of the squares to stay above 0.25 nits. Compute the median signed change
in log2 luminance with a 0.05 nit offset. Flag a first step over 0.25 stops
in either direction when the following step is at most 0.10. This catches
a lamp remaining active for one frame on a cut. Dark fades and recordings
that miss the cut cannot establish whether that first frame was correct.

Use `--check-streaming` to verify an existing cabin recording. Add `--full-batch`
to either command to reproduce the original 32-request stress condition.
The current scheduler often has only one pending job at the river. A normal
streaming pass cannot establish that the stress condition ran.

For the next build, record only the new PT flight. Run
`tools/cabin_sweep.py NEW_PT --compare GAME_FOLDER --previous OLD_PT --video review.mp4`
to measure all three and review the 12 angles side by side. Use a new filename.
The optional video uses ffmpeg and OpenCV. Each panel shows its actual time
from the cut, sampled nearest to 8 fps with the same HDR to SDR mapping.
Judge brightness and colour from the HDR table. The comparison also reports possible
flashes across cuts 14–26, including shots without skin measurements. Within a shot,
the 75th percentile of a sparse brightness grid must more than double and gain over
2 nits relative to samples on both sides within 0.35 seconds. Check the original
frames and scene fit log at the reported time. A sweep can miss single-frame flashes.

## Cabin lighting trials

Use the shared analysis Python. For a change to the temporary colour of an unseen moving hit,
run `tools/cabin_trial.py captures/<fresh-folder> --replay tools/cabin_trial.json`. Each JSON
entry names a candidate and gives a local HLSL float3 expression for reflectance. Keep three
entries in order. The current shader in the working tree is the control. One flight includes
all four. This is a development build in `build/cabin-trial` (`build.ps1 -CabinTrial`). Only
its character diffuse shader uses the generated source. The runner backs up the installed
add-on, swaps in the trial using `route_ab`, closes the game and checks restoration. Keep
the run folder until restoration finishes. It holds the plan, generated shader, binary and film.
To repeat the measurement, omit `--replay` and the plan.

Use the 3840×2160 Chapter 12 opening. Each 2×2 block of 64-pixel squares holds the control
and three candidates in reading order. The tool measures the inner 42 display pixels on each
axis, where upscaling mixes less across boundaries. It counts a rise of over 40% and 0.4 nit
above both neighbours within an 8-pixel search. Check the affected fraction per variant
because the torso box covers unequal numbers of sites. Ten sites is a screening threshold.
If the control does not flash, repeat. Swap assignments with `--rotate 3` in a fresh folder
(XOR the square index with 1, 2 or 3). The squares cover different pixels and share history
through reconstruction. Confirm a promising change on uninterrupted full frames using
`cabin_motion.py`. This tool cannot screen arbitrary geometry, timing or scene-wide changes.

## In-Game Performance, Noise & Visual Sessions
- `tools/tests/test_save_recovery.py` checks ambiguous profiles, interrupted staging, corrupted backups and marker recovery on Windows with synthetic files. Automated replay requires one Steam save profile. If verification fails, preserve `build/game_session.json` and `build/saves_kept/` together for recovery. Never clear a marker before checking the original hashes.
- `tools/session/lifecycle.py` drives startup, title input, world readiness and exit checks under the caller’s profile lock.
- `tools/session/replay.py` owns staging, cancellation, Steam dispatch and verified recovery transitions under the profile lock.
- `tools/session/journal.py` owns the Windows profile mutex and atomic recovery marker. `tools/session/profile.py` discovers the save set and verifies file identity during restore.
- `tools/session/save_history.py` retains displaced files across replays. Before the next backup, each `session-*` copy moves to `build/save_history/<SHA-256>/<original filename>`. Identical revisions share a copy. History stays local until manually removed.
- `tools/session/steam.py` parses the Steam log and matches launches to session requests.
- `tools/game.py` — `start` (through Steam, loads the newest save, waits for the world; `--settle 45` before a film: the game streams from the drive for half a minute after a load; waits up to `--launch-timeout` while Steam's own log shows the launch under way, an update first), `close` (only a game it started, by its process or by Steam's log of a launch it asked for; exit code 3 for a fatal error in Unreal's report for this process or a Windows crash event), `status`. Never sends Esc. `start` keeps a copy of every save file in `build/saves_kept` and `close`, once it has closed its game, restores the original files and removes only the staged slot if its digest still matches. Unexpected new slots stay in the profile. `start --save FILE` reuses a byte-identical manual save when selecting a row automatically. Otherwise it stages a test save in a free slot from 28. Automatic selection requires a unique timestamp in the save, otherwise the launch stops. `close --put-back` puts the saves back when the session's game crashed (the game already ended).
- `tools/check_cabin.py FOLDER --replay` compares short and extended character rays in the Chapter 12 cabin and checks the river cliff. `tools/cabin_motion.py FOLDER --replay pt` records the pullback, locates brief flashes and measures skin colour, brightness and highlights. Choose `game` for game lighting, `terms` to isolate reflection terms or `dark` to repeat without local lamps. The `glossy` replay omits moving hits from character diffuse rays on even squares during the first shot of Barret, then compares glossy lighting with and without moving blockers on alternating squares of the same frames. Both tools use the shared analysis Python and a fresh folder per flight. Omit `--replay` and its arguments to measure saved captures.
- `tools/check_place.py OUT_DIR SAVE --windows 8 --pictures` — Replay a save with the shared analysis Python. Wait for fresh renderer reports, sample the HDR picture at the first and last report, close and check the saves, restore the cached sky brightness and keep the whole ReShade log. Fails on a GPU report, stalled log, no scene fit, late records, unchecked decodes or oversized entries. With `--game-lighting` the script checks F2 took effect and requires geometry readbacks instead of fit. With `--full-decode FINGERPRINT` it requires a completed base decode of that group in a full batch after loading (`GpuCrashReport=1`). With `--inspect-views --full-decode FINGERPRINT`, the test temporarily replaces environment UV reads with an index survey and writes zero UVs. Use it for diagnostics only. It checks each completed full batch for matching live position and UV views and in-range indices. A group can finish during loading, so inspection includes startup for PT and starts at the confirmed toggle for F2. This cannot verify sparse tile mappings. Use `--owned-uv` in place of `--inspect-views` for the typed read control. At command list close this reads a private, index-coded R16G16_FLOAT buffer. Earlier replays stay in index inspection mode. Require three verified values per stored triangle on each non-stale base control and at least one full control batch of the named group. Both modes distort materials. With `--trace-transfers` the harness keeps game UV reads off, records sparse-buffer events to `transfers-*.muv` in the run folder, and joins each base observation to its command list recording and submission. Run `tools/measurements/mesh_transfers.py OUT_DIR FINGERPRINT` to recheck the entire log including startup. The detailed events for that group are in `mesh-events.txt`. These are callback times. They cannot establish GPU completion or sparse tile mapping. On a GPU failure the script matches the first unfinished decode to the latest trail row for that list when its close had a single survey. Use a new output folder for each run.
- `tools/route_session.py` — A scripted run-around, measured: `OUT_DIR --route KEYS:SECONDS[@DX],...` (`@DX` = mouse px per 1/100 s, about 20 px a degree; `wait:S`); prints frame times and spikes per step, each stop and start of the scene's fit, and the ray tracing's "Frame spikes" lines. `--film NAME [--every N --scale N --crop X0,Y0,X1,Y1 --toggles ...]` films the route with the add-on's capturer (guards the drive's free space; a filmed run is not a timing run); `--look PNG` takes one picture. Only the first route after `game.py start` begins at the save's place.
- A/B reports require successful launch, route, shutdown and restoration in `arm.json`. Failed or interrupted runs stay on disk for diagnosis. Historical runs lack exit codes and remain readable when the recorded steps show no lost focus.
- `tools/route_ab.py` — Arms of one route compared, run by turns: `OUT_DIR --arm NAME[:ini=SECTION:KEY=VALUE+off=PATH+fresh=PATH+noscs+notex+noanswers+plain+addon=FILE] ... [--runs 3]` (`fresh=PATH`: a file the game or our add-on keeps, none for the run, as `noanswers` for our shader answers) (`addon=FILE`: another build of our add-on for that arm, two builds by turns); each arm's changes to the installed ini and the game's folder are undone after its run (`--restore` after a killed batch). `--report` prints the table (stalls in ms, jitter as shares of the median; a run PresentMon recorded nothing of, the monitor off, by the ray tracing's "Frame spikes" lines) and where in the route each run's stalls fall; `--watch` adds the CPU sampler's watch and a trace of Windows' graphics kernel to each run (`--watch cpu`: the sampler alone); `--film FOLDER` films each run's route instead (`toggles=T` in an arm: the capture's toggles, `enabled=0` for the game's own lighting as the control). One arm's stall totals spread 2-3x from run to run: three runs or more an arm.
- `tools/cut_film.py` — The first frames of each shot in the Chapter 12 cabin, every present in 4K, for what goes wrong right after a camera cut (skin above all). `record FOLDER game|default|rt|pt [--quality] [--shots 14-26] [--set TOGGLE=VALUE] [--ini KEY=VALUE]` films one flight and closes the game; `sheet OUT.png FOLDER,... SHOT FRAME,...` puts films side by side; `noise GAME,FOLDER,...` measures the grain on skin against the game's own film. Use `--addon FILE` to try a build for one replay. The recorder needs 16 GiB free beyond the film itself.
  For hair, record each mode separately with `--frames 24 --box 1160,190,3360,1140` and run `hair FOLDER[,FOLDER...]` before deleting the raw films.
  Compare native hair, skin and seat patches over the first 320 ms. Fine contrast includes strands and generated frames can repeat. Inspect matching frames with `sheet --ms` before attributing differences to noise.
- `tools/chapter_tour.py` — The opening of any chapter under every lighting: `record FOLDER CHAPTER` starts it from the cleared save by Chapter Selection and films the same moments in the game's lighting, PT and RT (`--modes` fewer of them, `--also NAME:TOGGLES` one of its own), then the first two frames of the camera cuts after them; `sheet` and `cuts` put them side by side; `grain`, `dots` and `faces` score whole pictures for streaked noise, for lone bright dots against the game's own pictures, and for how each face is lit, and write the worst places at full size. For faces, hair and rooms no fixed route covers. `opening FOLDER CHAPTER MODE` starts at the load. Its `opening_request.json` records the add-on SHA-256, options and requested sequence. Verify what ran in ReShade.log.
  For one mode from the first cut, use `opening FOLDER 2 pt` (six cuts, 4 presents each, 800 MB), then
  `cuts FOLDER sheet.png` to check the view. In the inn, `specks FOLDER --cut 5 --box 24,1360,1360,1950 --squares 128`
  counts floor spots that disappear in one present. The pixel count includes larger flashes that a spot count misses.
  At 4K with 1920x1080 input, 128 output pixels span one 64-pixel test square. The split columns report mean nits
  on the two sets of squares in both frames, area above 0.05 PQ and peak rise in thousandths of PQ.
  Use `--distinct` to skip consecutive identical luminance images. With a full 4K shot, use
  `specks FOLDER --cut 5 --box 40,320,92,710 --distinct --patches` to follow the post to the left of the
  curtain. Omit `--box` to locate the largest fading area across the frame. The coordinates include the
  capture offset. With at least five distinct frames the summary compares box brightness in nits with
  the fifth, showing both the first difference and the most extreme difference up to that point.
  Present indices start at zero and include skipped duplicates. Motion can register as a change in light.
  [First-frame Kalm tests](../RayTracing/docs/lighting-tests.md#tracking-a-flash-to-a-ray-in-kalm) cover spot size and brightness.
  [Daylight tests](../RayTracing/docs/lighting-tests.md#sampling-daylight-through-openings) compare extra samples on alternating squares with the earlier reflection sampler.
- `tools/compare_film.py` / `tools/native/screen_film.cpp` — The same moments of the game under each lighting for comparison videos: `record FOLDER original|uncapped|game|default|rt|pt[-quality] flight|CHAPTER [--seconds S] [--gain G]` films the screen in 4K at 60 pictures a second through one session (the Chapter 12 flight or a chapter's opening) and times the game's presents beside it; `original` is the game with every part of ours off, `uncapped` the same without its 120 fps limit. `--unfilmed` only times it: the figures to quote. `fps FOLDER [FROM TO]` prints them. `hold FOLDER CHAPTER SHOT AFTER --light NAME:TOGGLES ...` films an opening (or, by `flight`, the Chapter 12 save) up to one moment of it, holds the game's clock there and takes the same pose in each of those lights, a 4K picture each. `NAME@SETTLE` gives a light so many presents to settle, `--also SHOT AFTER` goes on to a later moment and takes it in all of them too, `--seconds 0` films nothing. `stills FOLDER` makes such pictures of any session's captures.
- `tools/measurements/moving_grain.py FOLDER [--box X,Y,W,H] [--csv FILE] [--map FILE.npz]` measures changing detail in a 4K `compare_film.py` recording. It follows motion across distinct screen presents and scores every 48-pixel tile at full resolution. Inspect the worst places in motion to tell noise from moving edges. For each separate Chapter 14 RT and PT run at gain 3, `--helicopter --start 20 --end 26` checks the ceiling and the wall above the rear window. It anchors both intervals to the cut to Rufus and fails above one luma level of change at the 95th percentile. Omit the times to survey the whole film too.
- `tools/compare_video.py` — Those films made into videos and pictures: `video SCRIPT.json OUT.mp4` puts two of them on either side of a moving line, lined up by what is in the picture, each side named with its mode and its frame rate at that moment; `still OUT.jpg FILMS SCENE MODE,MODE SECOND` one moment side by side; `offsets` how well two films line up.
- `tools/windows_hdr.py` — Windows' HDR setting: `status` reads it. A test in SDR needs it off (the game follows nothing else), which is the user's to allow each time; `switched_off()` puts it back whatever happens.
- `tools/measurements/scene_log.py` — How our copy of the scene did over a session, a line a log: how often it agreed with the picture and how far its points were off, how full its pools got and what found no room, the most video memory, the sky. What is missing from our scene shows there before it does to the eye. `--least 95` makes it a check; `chapter_tour.py` prints it after each tour.
- `tools/drive.py` — One game session driven step by step, for what no fixed route covers (menus, a chapter's opening, faces in the main menu). `open FOLDER game|default|rt|pt [--quality] --save FILE [--ini KEY=VALUE]` in the background, then `send FOLDER NAME STEP ...` for keys, turns, clicks and films, each send answered by a picture; `face=HEADING` and `tilt=PITCH` turn the camera to a view and check it in the log, so two sessions film the same one; `--steps FILE` runs a written list. `send FOLDER done` closes the game and puts saves and settings back. For a single trial, pass `--addon build/CombinedLighting/FF7RebirthMods.addon64` to `open`. It backs up the installed add-on, swaps builds while the game is closed and checks the original bytes on return. If interrupted, close and restore the save first, then run `tools/route_ab.py PARENT --restore` on the parent of the session folder to undo outstanding swaps there.
- `tools/sdr_picture.py` — An HDR picture as 8-bit sRGB in its own hue (`to_sdr`), for every tool that writes PNGs.
- `tools/shared_python.py` — Imported first by the session tools: a Python without numpy starts the same command again with the shared analysis Python (`FF7REBIRTH_PYTHON` names another).
- `tools/cpu_tools/hang_dump.py` — Who a stuck process waits for: `write PID` saves its threads, `read FILE.dmp` prints their stacks with our functions named, and what a crash was reading or writing. `game.py close --force` writes one to `build/hangs` before it ends a game that did not close.
- `tools/installed_ini.py` — Reads or sets one key of the installed `FF7RebirthMods.ini`, keeping every other line and line ending.
- `tools/frame_spikes.py` — The one reader of the ray tracing's "Frame spikes" log line (a ten-second window's presents, the late ones, the slowest), for `route_session.py`, `route_ab.py` and `RayTracing/tools/spike_lines.py`; `check_contracts.py` holds it to the add-on's wording.
- `tools/tests/test_analysis.py` lists and runs the offline session and image analysis suites for local preflight and Windows CI.
- Session test modules cover ownership and saves in `tools/tests/session_launch.py`, route restoration in `tools/tests/session_routes.py`, footage in `tools/tests/session_recordings.py`, light comparisons in `tools/tests/session_lighting.py` and performance calculations in `tools/tests/session_timing.py`.
- `tools/package_notice_hashes.ps1` computes expected notice digests from the original files for both package variants.
- `tools/package_parts.ps1` selects settings and required dependency notices from the build manifest.
- `tools/lighting_release.ps1` prepares the six-part ZIP and notes from its verified guide. Build `load_trace` and `FF7RebirthModsLighting` first. The extracted add-on must match the build and load twice with each of the supplied defaults, leftover standalone INIs, saved preview choices and a reset to defaults. Use `-Tag CombinedLighting-v0.1.0-rc.1 -Plan` to inspect paths or replace `-Plan` with `-TestedAddonSha256 <digest>` to package. The series is in `Combined/lighting-version.txt`. CI verifies these tags without publishing. Regular Combined tags still select five parts.
- `tools/check_combined_defaults.ps1` compares every active setting in the ZIP with that profile's source INIs and Combined's migration flags. It catches missing entries and extra test settings such as a capture path. The archive checker also verifies hotkeys and pins the important defaults independently.
- `tools/check_standalone_package.ps1` compares every standalone ZIP member with the selected build, pinned DXC and original inputs. Both package types use `tools/check_package_files.ps1` for exact inventory and digest checks. Run `tools/tests/test_package.ps1` for malformed ZIP cases.
- `tools/tests/test_session_tools.py` — Tests of the session tools' own decisions with no game and no Steam (whose game `game.py` may close, by a recorded Steam log; `route_ab.py`'s add-on swap and its report by the log); run by `check_fast.ps1`.
- `tools/cpu_tools/crash_offset.py` — Lists the game's Application Error events and names an offset inside our add-on from the build's PDB.
- `python tools/measurements/flight_hitches.py DIR [DIR ...]` locates the Chapter 12 flight spikes in the 45 or 90 second routes in [Streaming Fix’s measurements](../StreamingFix/docs/recon.md#the-high-priority-tasks). It aligns the runs to a separate GPU burst and prints the slowest frame and its GPU busy time in each window.
- `python tools/measurements/flight_hitches.py --opening DIR [DIR ...]` checks the first transition in the separate `time_arms.sh` runs. Set `SECONDS_=32` or longer. It reports the worst frame between 8.8 and 11.2 seconds, its GPU and CPU busy times, and rates from 3 to 30 seconds. CPU busy can include waits. Use the saved logs to verify the scene and lighting.
- `python tools/measurements/flight_table.py captures/compare/NAME --archive dist/FF7RebirthModsLighting-v0.1.0-rc.1.zip` verifies the extended schedule. Use three rounds of `base game same default defaultq rt rtq pt ptq`, reversing the first order in round two. Use the `game` command with `NpcMotion/SuperResolutionPreset=0` for `same`. Keep the transcript beside each directory, the actual `session.ini` and the runner's `trial.json` containing the ZIP, add-on and graphics SHA-256 in `package`, `binary` and `profile`, the command's `mode`, exit `code` and `restored` flag. All lighting runs must pass RR checks. Append `--working-copy` only for local experiments. The public check requires a clean revision.
  Once measured, pass `--packaged-guide UPDATED.zip` alongside the original `--archive`. Every entry outside INSTALL.txt must match byte for byte. This also checks the current guide, measured rows, add-on and archive hashes and companion notes. Use `--check-docs` on an unchanged release archive.
- `python tools/measurements/frame_delivery.py ReShade.log presents.csv anchor.json` compares rendered frames and screen changes with frame generation. Use one swap chain, lighting counters and PresentMon `--qpc_time`. Record the start counter in `tick`, frequency in `freq`, corresponding local seconds since midnight in `wall` and trace duration in `seconds`. The tool trims both ends to whole counter intervals, ignores undisplayed presents and checks coverage. A whole render interval without any presents invalidates the trace, even when a long display interval bridges the gap. Check PresentMon's lost-event warnings and compare the counts with an independent run. For delivery alone, `--no_track_gpu` reduces the amount of trace data. FrameLimit LogStats adds samples of the counted multiplier. These samples can miss short transitions. Tearing permission does not establish visible tearing. No latency measurement is implied.
- `python tools/measurements/flight_table.py captures/compare/NAME` rechecks the full 4K Chapter 12 table for a clean build. Record `base game default rt pt rtq ptq` then `ptq_2 rtq_2 pt_2 rt_2 default_2 game_2 base_2` with `time_arms.sh` and `SECONDS_=148`. The checker compares the lighting counters and the 143-second samples. Each rate is the mean of the run rates, with the slowest 1% taken in each run separately. The counter timestamps must show the second pass in reverse order. Add `--check-docs` to check the rows in the install guide, release notes and lighting status.
  For the 0.1 candidate, include `defaultq` (shadows and AO on Quality) in the first pass and `defaultq_2` at the opposite end of the second. Run every mode once more with suffix `_3`, then add `--passes 3 --shadows-quality --check-rr` to the checker. Keep the same order within each pass across builds for `--against`. The historical `default` folder means shadows and AO on Performance. The current lighting preset for a new install is PT Performance.
  `--against captures/compare/BASELINE` pairs the same modes and pass order across two complete tables and reports the change from the baseline. It rejects reused runs. Two passes show repeatability within this route only.
  `--check-rr` verifies both RR views, the request for preset F via Auto and the loaded 310.9.16 runtime on every lighting run in both tables. Use it when reproducing the guide on the test PC. It cannot see a driver override. Older logs can still be compared without this option.
- `tools/time_arms.sh` — Time Chapter 12's flight for the table in `RayTracing/docs/state.md` with `SECONDS_=148 bash tools/time_arms.sh NAME base game default rt pt rtq ptq`. Each run checks the monitor before launch and measures seconds 3 through length minus 2 (length defaults to 150). Each log sits beside its folder as `captures/compare/NAME/ARM.txt`. A failed session, restore or timing check stops the batch. Recheck saved runs with `python tools/compare_film.py fps FOLDER 3 146 --check`. This requires one swap chain, continuous independent flips and valid CPU and GPU timings throughout the interval.
- `tools/rest_times.sh` — Frame times at rest where a save stands (Kalm waits for the processor, not the graphics card), with a processor profile if asked (`PROFILE=15`).
- `tools/perf_session.py` / `tools/cpu_tools/perf_report.py` — Interleaved PresentMon frame-time tests and summary tables.
- `tools/noise_session.py` — Temporal flicker/noise measurement with per-mod toggles.
- `tools/orbit_session.py` / `tools/orbit_faces.py` — Camera-orbit motion smear/lag capture and face-blotch analysis.
- `tools/framelimit_session.py` — Frame pacing / latency verification for `FrameLimit`.
- `tools/cpu_tools/log_stalls.py` — Which of a route run's long frames have a ReShade log line in them, and how long the log's writes took (the time between two lines one thread writes back to back: RenoDX's pair for each new root signature): `RUN_DIR... [--over 10] [--slow 4]` on folders of `route_session.py` / `route_ab.py`.
- `tools/native/cpu_sampler.cpp` / `tools/cpu_tools/cpu_profile.py` / `tools/cpu_tools/cpu_symbols.py` — Sampling CPU profiler and PDB symbol breakdown for game + add-ons. `--threads 200` samples every thread (the default twelve busiest leave out pool threads that hold a lock), `--watch NAMES` records for the named threads what they wait for and which thread holds it.
- `tools/cpu_tools/cpu_hitches.py` — A sampling made during a route, read frame by frame: `PREFIX RUN_DIR [--over MS] [--waits] [--budget] [--build DLL] [--game THREAD] [--under RVA]` prints what each thread did inside the slow frames beside an ordinary frame, the watched threads' waits with the lock's holder, our add-on's time by callback, and the game's own functions on one thread (`--game "thread #0"`: the game thread). `--under cf232a` shows where the KBD tick ran in each slow frame and how many samples took each path through it. `tools/cpu_tools/game_symbols.tsv` names the game's RVAs it has met (one build of the game).
- `tools/native/shown_frames.cpp` — Dev-only ReShade add-on that keeps every presented picture, Frame Generation's included; loaded by `NpcMotion/tools/nvidia_files_session.py --with`, read by `NpcMotion/tools/fg_hud.py` (the HUD in generated pictures against the game's own). The word `textures` in its `go` file keeps every full-screen texture in use instead (what Streamline is handed, and DLSS-G's own).
- `tools/native/queue_race.cpp`, `tools/startup_test.py` — Starts of the game by turns for a fault of its first seconds, with a dev-only add-on that forces or watches the engine's race at its list of GPU queues (`StreamingFix/docs/recon.md`, "The crash at the start"): `OUT_DIR ARM... [--runs N] [--hold MS ALL_MS QUEUES]`, 25 s a start.
- `tools/native/gpu_timer.cpp` — Dev-only ReShade add-on timing Shader Injector passes on GPU.
- `tools/measurements/shot_bands.py` / `tools/decode_png16.ps1` — Still-view texture-detail comparison and 16-bit HDR PQ PNG decoding.

## RenderDoc Capture & Analysis
- [Graphics tools](../RayTracing/docs/graphics-tools.md) covers the game and add-on separately, including the PIX and Nsight Graphics replay, GPU counters and Ghidra checks.
- `tools/launch_rdc.ps1` / `tools/psopatch.py` / `tools/rdc_scripts/rdc_trigger.py` / `tools/wait_capture.sh` — Launch game under RenderDoc 1.47 (disabling the driver PSO cache and any local D3D12 proxy for the capture), trigger, and wait for `.rdc`.
- `tools/game_clock.py` — Freezes the running game's clock, steps it at a frame rate or lets it run (`drive.py`'s `freeze`, `step=FPS` and `run`): a pose held for comparing pictures of it.
- `tools/rdc_scripts/rdc_place.py` — A frame of a place that only the game's menus lead to: the game under RenderDoc with a test save, driven with `tools/drive.py send`'s steps and one more, `frame=N`; closes the game and puts the saves and the folder's DLLs back.
- `tools/rdc.sh` — Run any RenderDoc Python script headless (`RDC_FILE=... RDC_OUT=... tools/rdc.sh <script>`).
- Set `RDC_SHADERS` to a private directory for `RayTracing/tools/rdc/rdc_batches.py` to save shader binaries, disassembly and sampling details. See the [Chapter 13 captures](../RayTracing/docs/lighting-tests.md#chapter-13-renderdoc-captures).
- `tools/rdc_scripts/rdc_survey.py` / `tools/rdc_scripts/passes.py` — List draws/dispatches with bound resources and group them into passes.
- `tools/rdc_scripts/rdc_inspect.py`, `tools/rdc_scripts/rdc_events.py`, `tools/rdc_scripts/rdc_flow.py`, `tools/rdc_scripts/rdc_rootsig.py`, `tools/rdc_scripts/rdc_pixhist.py`, `tools/rdc_scripts/rdc_drawbox.py`, `tools/rdc_scripts/rdc_clears.py` — Inspect draw state, API calls, data flow, root signatures, pixel history, screen bounds, and the clears with the draws between them by target.
- `tools/rdc_scripts/rdc_bufdump.py`, `tools/rdc_scripts/rdc_texdump.py`, `tools/rdc_scripts/rdc_shaderdump.py`, `tools/rdc_scripts/rdc_thumb.py` — Extract raw buffers, textures, shader bytecode, and thumbnails.

## Game Executable & UE Asset Analysis
- `tools/inspection/disasm.py`, `tools/inspection/xref.py`, `tools/inspection/xref_addr.py`, `tools/inspection/callers.py`, `tools/inspection/cvar_refs.py`, `tools/inspection/memread.py` — Disassemble `ff7rebirth_.exe`, trace string/RVA xrefs and callers, locate CVars, and read live memory (read-only).
- `tools/ue_export/` (`Program.cs`), `tools/measurements/level_lights.py`, `tools/measurements/augment_lamps.py` — Export unversioned UE assets (using `gamedata/usmap`) and cross-check/augment off-screen level lights. `ue_export ... --list <regular expression>` prints the packages' paths.
