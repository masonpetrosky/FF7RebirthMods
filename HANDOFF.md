# Handoff

**Combined 0.3.0, a private candidate (2026-12-25).** Start with [the status page](RayTracing/docs/state.md): what
runs, what was tested, what is left, what is installed.

- For ReShade 6.9.1 with full add-on support. The player's two mode switches are exclusive. Ray tracing has independent
  GI, reflections, shadows and AO. Path tracing has a joint integrator. Both rely on DLSS Ray Reconstruction.
- Both have one look: the traced light, with a third of the artists' baked light under it (the user's ruling of
  2026-12-24; `RayTracing/docs/recon.md`, "One look"). There is no raw or matched mode.
- Keep `ExperimentalLighting=0`. The old stop decision and launch schedule are historical. Leave the public 0.1.0-exp1
  experiment, the 0.1.0 draft and the standalone listings alone. See the [installation guide](Combined/INSTALL.txt).
- To look at a place in the game: `tools/chapter_tour.py` films a chapter's opening in each mode, `tools/drive.py`
  loads a save, walks and films by a list of steps, `tools/cut_film.py` films the shots of Chapter 12's cabin. Saves kept
  for it are in `build/test_saves/`, among them `kalm_inn.sav` (Chapter 2, a room by day) and `ch3_mine.sav`. In the
  game `tab` opens the map.

## Previous working notes (2026-12-20)

**Model update, private candidate.** See [the DLSS test notes](NpcMotion/docs/dlss-models.md).
SR Auto now clears the game's explicit E hints during feature creation, or requests K on RTX 20/30.
RR Auto requests F with the existing older-library fallback. The UI recomposition request is conditional
on the loaded Streamline and DLSS-G versions. The package still uses the player's own runtimes.
That day's install used 7534bc9. It kept the 237 FPS limit, personal bindings and crash
diagnostics. All six parts loaded with ReShade 6.9.1 and RenoDX. The 4K check measured 3,080 frames
without skipped lighting passes. All 1,800 RR evaluations between samples received matching guides.
The game was closed and saves verified. See the private project index for rollback instructions.

**Chapter 12 review, 2026-12-20.** Keep 0.2.0 private. The new build supplies the correct
pre-fringe input to RR on one-frame format changes. Check the [flight results](RayTracing/docs/archive/state-20261220.md)
and run `tools/check_lighting_session.py --flight <ReShade.log>` with the shared Python.
The large hitch in one unfilmed run is unresolved. The old 32 capture-based checks need their
binary inputs restored or new reference scenes. The review used a separate configuration.
Pushing main builds and tests every package but uploads none (since 2026-12-21). Only a version tag publishes a ZIP.

## Previous handoff (2026-12-13)

**2026-12-14 update.** Path tracing development has stopped. [Nexus 2627](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627)
hosts the unfinished combined build 0.1.0-exp1 for developer reference only. Do not recommend it for playthroughs.
The root README credits Catalyst and links reusable components. This supersedes the launch schedule below.
Leave the 0.1.0 GitHub draft and standalone listings as they are. See `RayTracing/docs/state.md`.

Claude (Opus 5.5) did the work here up to 2026-12-13 and is handing it to the next agent.
This page is a picture of where things stand. It does not set an order of work: the next steps are yours to judge.
Everything here points into the repository's own docs, which stay the record (this page will age; they are kept
current).

## What this is

All of our FINAL FANTASY VII REBIRTH (PC) mods in one repository, built by us from the game itself, public SDKs and
libraries, never as patches to anyone else's mod. Six ReShade add-on parts ship together as one combined add-on,
`FF7RebirthMods.addon64` (`Combined/`, `docs/one-addon.md`):

| Part | In short | Public as a standalone |
|---|---|---|
| `VegetationAndHairFix/` | undithered foliage, soft-edged hair and fur | 0.3.1, Nexus 2443 |
| `NpcMotion/` | NPC motion vectors, DLSS settings, DLSS-G, and the Ray Reconstruction our ray tracing is denoised by | 0.2.0, Nexus 2441 |
| `Anisotropic/` | 16x anisotropic filtering | 0.1.0, Nexus 2442 |
| `FrameLimit/` | one limit on displayed frames, frame generation included | 0.1.0, Nexus 2498 |
| `StreamingFix/` | no long frames while the game streams (upload pages kept, ReShade's log cached) | no |
| `RayTracing/` | ray-traced and path-traced lighting from the game's own geometry | no |

`TextureUpscaler/` (Python, Nexus 2440) is separate. The combined add-on's 0.1.0 is a GitHub draft. Decided by the
user: it launches when ray tracing and path tracing are ready, on one new Nexus page named for them; that launch
deprecates the standalone add-ons, which get no point releases meanwhile, and nothing known is left for after it
("let's make this mod excellent before launch"). Every public step (GitHub release, Nexus upload or edit) waits for
the user's OK, each one.

## Where the ray tracing stands

The work of the last weeks is almost all `RayTracing/`. Read `RayTracing/CLAUDE.md`, then `RayTracing/docs/state.md`
(a short milestone page). `docs/plan.md` and `docs/recon.md` are over a thousand lines each: search them.

- **What it does:** the path-traced mode is the default: direct light by ReSTIR DI, indirect light by a path tracer
  with a world-space bounce cache, light from glowing props, ray-traced reflections and water, all from a scene built
  each frame out of the game's own meshes (copied, cut and decoded from its mesh pool as it streams), denoised by DLSS
  Ray Reconstruction (run by NPC Motion). The game's lighting takes over for any frame where our scene does not fit
  the view.
- **How it is judged:** offline, 36 GPU tests on RenderDoc captures of the game (Kalm by day, the market at sunset,
  the ship's bar and deck among them), the shape held
  against a reference path tracer of ours and the level against the game's bake (`RayTracing/docs/rr-offline.md`); in game, from logs, PresentMon and the add-on's own frame capturer.
- **Played so far:** the user has only played on the cruise ship (Chapter 5) and said on 2026-12-13 "We're not ready
  for launch" until other places seem right too. What looks wrong to them arrives as a ReShade screenshot (M6 / Page
  Down) whose time is matched to the add-on's log.
- **The last session (115, the first places past the boat):** the GPU was lost twice in three chapter loads. In
  Chapter 12's first cutscene it was a hang in our base pass decode (a decode given sizes that were not its own cut's
  could write up to the whole buffer for each entry); that is now guarded and counted (`79040f7`), but what hands a
  decode stale sizes is not yet known. In Kalm's inn (Chapter 2) it was an MMU fault whose step is unknown (the crash
  report was off then; it is on now). On a canyon river in daylight (Chapter 12), our reflections show a near-white
  band along each cliff's foot (99 nits against the game's 20) and the open water twice the game's: reflection rays
  there meet nothing of ours and fall back to the sky. Otherwise the canyon ran clean (no spikes, our scene fit every
  frame, our GPU work 7.1 ms a present). Details: `RayTracing/docs/recon.md`, "Beyond the boat" (2026-12-13). The
  evidence is in the git-ignored `captures/2026-12-13-beyond-the-boat/`: the hang's ReShade log with its crash report
  and trail (`hang_ch12_reshade.log`), the river run's log, the labelled capture of the band (`dumps/`, three steps:
  ours, our reflections off, the game's; `look_ours.png` / `look_game.png`), and the small scripts that drove the
  game's menus (`menu_helpers/`).
- **Not yet seen at all:** the Grasslands (fast travel is closed at the start of Chapter 2 and of Chapter 12, the only
  two chapter starts tried), riding, caves and night, neon (the Gold Saucer), most cutscenes, other PCs.
- **Open before the launch, as the docs list it:** `RayTracing/docs/state.md` "Next" (with what each item stands on),
  the "Left" lines of its sections, and the launch brief, `RayTracing/docs/plan.md` "Stage 8 (brief, 2026-12-09)"
  (items 3-6: other PCs, the log, what a player reads, the zip).
- **The tests:** the full gate (36/36 under GPU-based validation) passed on the final code and is saved as the
  baseline, so `RayTracing/tools/test_baseline.py diff` starts clean. A filtered run (`run_tests.sh --only`)
  overwrites the full run's output, so diff before running one.

## This PC

- RTX 5070 Ti (16 GB), a 4K 240 Hz HDR OLED, DLSS frame generation on (about 130 shown frames a second on the ship).
  When the monitor is off, PresentMon and screen grabs record nothing.
- **Installed 2026-12-16** in `End\Binaries\Win64` after a clean reinstall. ReShade 6.8.0 loads Combined
  from `3d10e48` with all five fixes and the game's lighting. Keep `Load=0` in `[FF7RebirthRayTracing]`
  and `RayReconstruction=0` in `[NpcMotion]`. The separate texture pack, RenoDX and SCSKiller remain absent.
  Use `tools/game.py start --plain` for this profile. It waits for ReShade's device line and leaves the fixes loaded.
- **Undo copies** of everything changed outside the repo live in `..\..\Backups\<Game>\<date>-before-<change>\`;
  `..\README.md` (the Projects folder's) lists every project's installs and how to undo each.
- **Saves:** the game's save folder is under `Documents\My Games\FINAL FANTASY VII REBIRTH\Steam\<SteamID>\` (OneDrive
  syncs Documents). All installed saves belong to the player, including slot 27 (Chapter 5, checked
  2026-12-23). Preserve it. The cleared save for Chapter Selection is now a temporary fixture,
  `build/test_saves/cleared_ship.sav`, from the private backup of Nexus 314. Stage it in a free slot
  via `tools/game.py`, as with `kalm_ch2_start`, `ch12_bronco_start` and `ch12_bronco_river`.
- **Shared tools** live in `..\..\Tools\` (RenderDoc 1.47, PresentMon, Ghidra, a Python with numpy, scipy, OpenCV and
  Pillow at `..\..\Tools\Python\analysis`). ffmpeg is winget's `Gyan.FFmpeg.Essentials` (under
  `%LOCALAPPDATA%\Microsoft\WinGet\Packages`, not on the PATH of older shells).
- **Seeing the HDR screen:** the desktop is HDR at 150% scaling (a screenshot from a process that is not DPI-aware
  comes out smaller than 3840x2160). ffmpeg's `ddagrab` with `output_fmt=10bit` gives the SDR picture, clipped at 80
  nits; `16bit` gives scRGB floats (1.0 = 80 nits), which ffmpeg's converters clamp to 0..1, so write `-f rawvideo`
  `rgbaf16le` and map it in numpy (as `tools/noise_session.py` and `tools/orbit_session.py` do). Raw frames run near
  1 GB/s even cropped to 1080p at 60 fps: record short bursts, and check frames against their time stamps.
- **Machine traps:** Windows Update's restarts while signed in are off by policy since 2026-12-12 (undo in
  `..\..\Backups\Windows\2026-12-12-before-no-auto-restart`); if a night run dies, the System log's event 1074 says
  what restarted the PC. An admin prompt raised while the game is in front never reaches the user: raise it with no
  game running. RenderDoc's viewer leaves `adb.exe` running, which locks the RenderDoc folder until
  `adb.exe kill-server`. Move folders with an atomic rename (`[IO.Directory]::Move`); PowerShell's `Move-Item` can
  leave a folder split in two when it fails.

## How sessions with the game run

The root `CLAUDE.md` holds the rules; `tools/README.md` indexes the tools. In short:

- `tools/game.py start [--save FILE] [--title]` launches through Steam and waits for the world; `close` closes only
  the game it started and puts every save file back as it was (`close --put-back` when that game crashed). Leave alone
  a game the user launched to play. Install with `tools/install.ps1 [-Build] -Tag <label>` (it refuses while the game
  runs, backs up the add-on, keeps the ini).
- The game takes input only while it is in front, from system input (`tools/perf_session.py`'s `tap`). Bring it
  forward once and never fight the user for the front. Claude never sent Esc, because Claude's own desktop app treats
  any system-wide Esc as its Stop button; `perf_session.py` refuses Esc while that app shows a window.
- Measuring and seeing: `tools/route_session.py` (scripted run-around with PresentMon and the add-on's log), the
  add-on's own frame capturer (`RayTracing/tools/capture_run.py`, step toggles such as `enabled=0` for the game's
  lighting or `reflections=0`; it needs `DumpFolder` set in the installed ini, `tools/installed_ini.py`), and films
  (`route_session.py --film`, `RayTracing/tools/film.py`). One-frame ffmpeg `ddagrab` grabs of the screen work.
- Offline GPU tests (`RayTracing/tools/run_tests.sh`, `--gbv` for the full gate) need the game closed and run one at a
  time. New captures: `tools/launch_rdc.ps1`, `tools/rdc_trigger.py`, the extractors in `RayTracing/tools/rdc/`; the
  recipe of an existing scene is in `RayTracing/tools/archive/dump_f9367.sh`.
- Papercuts still open are in `docs/harness-issues.md` (the closed ones in `docs/archive/`).

## How the user likes to work

The user's every-project preferences are in their private `%USERPROFILE%\.codex\AGENTS.md` on this PC (Codex loads
it; another agent should read it first). The ones this project leans on most: judge in game yourself, from recordings
and logs, never by asking the user to compare; lighting shape against the path-traced reference, its level from the
game's bake; describe what is seen by brightness, contrast, shape or pattern, never by colour; check `docs/keys.md`
before binding a key. Pre-approved here: pushing commits to this repository; installing new ray tracing (and NPC
Motion) test builds, with the game closed, a backup and a row in `..\README.md`; downloading and installing tools the
work needs. Each time the user's OK: anything public (Nexus, GitHub releases), and any other change to how the game
looks or plays.
