# Handoff

Where things stood on **2026-12-26**, when Claude (Opus 5.6) passed this repository to ChatGPT at the user's wish. Read
this page, then `CLAUDE.md` (build, checks, rules for the game), `RayTracing/CLAUDE.md` and
[the lighting's status](RayTracing/docs/state.md). Those are kept current; this page will age.

## The short version

- **What this is:** our FINAL FANTASY VII REBIRTH (PC) mods, built from the game itself, public SDKs and libraries, never
  as patches to anyone else's mod. Six ReShade add-on parts ship as one, `FF7RebirthMods.addon64` (`Combined/`): ray
  tracing and path tracing of the game's own scene (`RayTracing/`), cleaned up by DLSS Ray Reconstruction (RR), which NPC
  Motion runs; NPC motion vectors and DLSS settings (`NpcMotion/`); soft hair and undithered foliage
  (`VegetationAndHairFix/`); 16x filtering (`Anisotropic/`); a limit on shown frames (`FrameLimit/`); no long frames while
  the game streams (`StreamingFix/`). `TextureUpscaler/` (Python) stands apart.
- **Combined 0.3.0 is finished, installed on this PC, and private.** The user plays it first: "I'm not ready to launch
  yet" (2026-12-25). Until they say so nothing goes public: no version tag, no Nexus edit, no post. The steps for that day
  are in [docs/one-addon.md](docs/one-addon.md), step 5.
- **Everything is on `main` and pushed.** No other branch, no stash. Two shelved experiments are patches in
  `docs/shelved/` (`docs/history.md` says how to bring one back).
- **Nothing is half done.** The open points below are known, and none was seen to bite in play.

## What the last night changed (2026-12-26)

The user asked two things.

1. **Why 160 fps without mods fell to 120 with ours and no lighting.** It was ours. In the Chapter 12 flight the game
   alone runs at 165; with everything loaded and the lighting off it ran at 101 and now runs at **155**. At rest in Kalm:
   150 alone, 130 before, **143 to 145 now**. The causes: the newer DLSS model we chose by default (1.5 ms a frame), RR
   that stayed on with the lighting off (3.5 ms), a crash diagnostic left on (0.35 ms), and work per draw on the processor.
   Now the game's own DLSS model is the default (`SuperResolutionPreset=0`; K and M are sharper and one setting away), F2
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
- **Installed private Combined `72f7b0f`** (backup tag `rough-72f7b0f`). The tested DLL and the one in
  `dist/FF7RebirthMods-v0.3.0-72f7b0f-checked.zip` have the same SHA-256. Preserve that exact DLL through
  packaging with `-TestedAddonSha256` and the hash recorded before testing. The checkout now includes later
  lighting changes. Keep this build private.
- Recheck the results with `python tools/flight_table.py captures/compare/inn_72f7b0f --check-rr`. All 14
  unfilmed Chapter 12 flights passed. Two 143-second runs per mode, opposite orders, Frame Limit alone 164.2 fps,
  lighting off 160.3, default 77.7, full RT and PT about 56 on Performance or 47 on Quality. Every mean was
  within 0.4 fps of `ea89d84` in `captures/compare/final_a`. The guide now uses `086e22d` below.
  Repeat if the renderer or defaults change.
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

**Checked private build `086e22d`** passed all 14 unfilmed flights (`captures/compare/water_086e22d`).
The guide, release notes and local drafts show its figures. The measured DLL is in
`build/first-transition/086e22d/`. Compare the sets with `python tools/flight_table.py captures/compare/water_086e22d
--against captures/compare/inn_e309fe1 --check-rr --check-docs`. Performance, the default and lighting off are
within 0.5 fps. Both Quality modes were 0.6 to 0.7 fps lower, see Open 1.

**That build flickered in cutscenes, as every one since `060811f`.** The people were missing from our scene in 11-16% of the
frames, which kept the game's light ([cause and fix](RayTracing/docs/recon.md#people-missing-from-every-second-frame-2026-12-26)).
`086e22d`, `e309fe1`, `72f7b0f` and `ea89d84` must not ship, and their speeds and zips are out of date. The flight check
now refuses them. Fixed in `1ada636` and filmed (`captures/compare/flicker_fix`).
**Installed: `2727c41`** (backup tag `flicker-2727c41`), the filmed code built from the clean commit.

## Open

0. **The speed table again,** 14 flights on the fixed build, then the guide, the release notes, the status and the local
   drafts. Judge point 1 by those.
1. **Quality, about half a millisecond.** [Some sessions](RayTracing/docs/recon.md#quality-half-a-millisecond-slower-in-some-sessions-2026-12-26)
   run the same ray passes a few percent slower. All five Quality runs of `086e22d` were on the slow side, though its
   shaders are those of `e309fe1` byte for byte. Next, alternate the two builds for four or more PT Quality
   flights (`private/first-flight/any.ps1`) before looking for a cause in the build.
2. **Flight spikes.** [Traced to Bonamik](StreamingFix/docs/recon.md#pre-roll-experiment-2026-12-26).
   Shorter simulation warm-up saves a few ms at the cuts but changes how clothing settles. Keep the
   stock count. Look for repeated work within the simulation if pursuing this. Recheck with
   `python tools/flight_hitches.py captures/engine-flight/check0A/profile`. The probe and 4K
   motion checks are local in `private/bonamik-study/`. Restored the exact installed build.
3. **Chapter 2, fifth cut.** [Broad reflections](RayTracing/docs/recon.md#the-first-frame-in-the-inn-2026-12-26)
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
   superseded by `086e22d` above. Restored and verified the installed `72f7b0f`, INI and saves.
   The measured binary is in `build/inn-probes/e309fe1.addon64` and
   `dist/FF7RebirthMods-v0.3.0-e309fe1-checked.zip`. Keep the release private.
   Compare the two sets with `python tools/flight_table.py captures/compare/inn_e309fe1 --against captures/compare/inn_72f7b0f --check-rr`.
   This verifies RR's loaded 310.9.16 runtime and Auto asking for F on both views. The driver can still
   override that request. Exact hashes and results in `private/inn-cuts/switch-tests.md`.
   **Next** for the occasional hair flash, replay the same probe sampling seed as a problematic
   game view frame and check indirect light and RR separately. Keep both the bright and normal examples.
4. **Never tested:** a whole playthrough, a card with less than 16 GB, another PC.
5. **Where more speed could come from:** rays through hair (in a close-up nearly all of the lamps' shadow cost; opacity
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
  (game and UI white 203 nits, peak 1000, film grain off) and `FF7RebirthMods.addon64` with the user's own INI (shadows and
  AO, AO radius 150, limit 237). RR runs on NVIDIA's 310.9.16, put in place of the game's 310.3 in `StreamlineSubset`.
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
  compare. Shape is judged against the path-traced reference, the level against the game's own light; the traced light
  leads and is pulled a little toward the game's art (2026-12-24).
- **Describe what is seen** by brightness, contrast, shape or pattern, never by colour. Check `docs/keys.md` before binding
  a key.
- **Report in the chat, in plain words:** what changed, what was not checked, one recommendation. No summary pages.
- **Fix the cause, before the launch:** "let's make this mod excellent before launch. Do the real fix" (2026-12-10).
- **Allowed without asking:** pushing commits here; installing test builds with `tools/install.ps1` (game closed; it backs
  up) and a line in `..\README.md`; starting and closing the game for tests when the user is not playing; tools the work
  needs. **Asked for each time:** anything public (GitHub releases, Nexus, posts), and any other change to how the user's
  game looks or plays.
