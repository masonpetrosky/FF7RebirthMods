# Repo-Wide Tools Index (`tools/`)

## Build, Verification & Deployment
- `tools/check_fast.ps1` — ~10 s CPU-only pre-flight (lint, contracts, `TextureUpscaler` tests, CPU C++ tests, `load_trace`, static DXIL checks); its last line is the last finished CI run on main (a warning when that failed).
- `tools/check_contracts.py` — Static invariants: include boundaries, INI/key registry, shipping shader hygiene, `common/links.hpp` `static_assert`s, DRED markers, and doc/map hygiene.
- `tools/install.ps1` — Game-closed install of `Combined` (`FF7RebirthMods.addon64`) with timestamped backup and `install-log.txt`.
- `tools/test_load_trace.py` — Automated load/unload/INI-migration/coexistence contract suite driven by `tools/load_trace.cpp` + `tools/load_trace_reshade.cpp`.
- `tools/fetch_dlss_sdk.ps1` / `tools/fetch_dxc.ps1` — Fetch git-ignored NVIDIA DLSS SDK headers and pinned DXC release into `third_party/`.

## Chapter 12 lighting across shots

Use `tools/cabin_sweep.py FOLDER --replay pt` with the shared analysis Python for the opening through
the cabin. Use another folder with `--replay game` for the control. The 1,140 HDR frames per flight
take 9.5 GB each flight at half the 4K display dimensions. Use
`tools/cabin_sweep.py PT_FOLDER --compare GAME_FOLDER` for matched blue/red ratios, brightness and
tattoo contrast on the original save. Inspect the sampled patches after changes in framing. Cuts
are timed by the camera log. The two flights are sampled independently. See session 124 in
`RayTracing/docs/recon.md`. The continuous recording samples every fifth present (every tenth
on game lighting). For a short PT regression run use `tools/cabin_sweep.py FOLDER --replay flashes`.
It starts one cut before the cabin and records 790 consecutive presents at 768×432 (about 1 GB).
It requires coverage of cuts 14–18 and fails on short, broad brightness spikes within a shot.
Use `--check-flashes` on that same folder to repeat the check without launching the game.
Check the log for loss of scene fit too. At the first frame, the brightness check compares
only with the next quarter second in the new shot. Keep `cabin_motion.py` for local flicker.

For a streaming change, use `tools/cabin_sweep.py FOLDER --replay streaming` (about 3.2 GB).
This checks complete shots through cut 26 in a 2,400-frame recording and waits for ten renderer reports
after cut 27. It requires the affected group to finish a base decode in a full batch from cut 19
onward. Missing that coverage fails the check even if the game stayed up. Check the changed
residency counts in the log and the recovered group's entries and stale triangles.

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
- `tools/game.py` — `start` (through Steam, loads the newest save, waits for the world; `--settle 45` before a film: the game streams from the drive for half a minute after a load; waits up to `--launch-timeout` while Steam's own log shows the launch under way, an update first), `close` (only a game it started, by its process or by Steam's log of a launch it asked for; exit code 3 when Windows recorded the exit as a crash), `status`. Never sends Esc. `start` keeps a copy of every save file in `build/saves_kept` and `close`, once it has closed its game, puts back any a session wrote or made (the session's own kept there as `session-<name>`): the user's slots and Continue stay theirs. `start --save FILE` brings a place's save (`build/test_saves`) in as a free slot from 28 for the session, which Continue loads; `close --put-back` puts the saves back when the session's game crashed (the game already ended).
- `tools/check_cabin.py FOLDER --replay` compares short and extended character rays in the Chapter 12 cabin and checks the river cliff. `tools/cabin_motion.py FOLDER --replay pt` records the pullback, locates brief flashes and measures skin colour, brightness and highlights. Choose `game` for game lighting, `terms` to isolate reflection terms or `dark` to repeat without local lamps. The `glossy` replay omits moving hits from character diffuse rays on even squares during the first shot of Barret, then compares glossy lighting with and without moving blockers on alternating squares of the same frames. Both tools use the shared analysis Python and a fresh folder per flight. Omit `--replay` and its arguments to measure saved captures.
- `tools/check_place.py OUT_DIR SAVE --windows 8 --pictures` — Replay a save with the shared analysis Python. Wait for fresh renderer reports, sample the HDR picture at the first and last report, close and check the saves, restore the cached sky brightness and keep the whole ReShade log. Fails on a GPU report, stalled log, no scene fit, late records, unchecked decodes or oversized entries. With `--game-lighting` the script checks F2 took effect and requires geometry readbacks instead of fit. With `--full-decode FINGERPRINT` it requires a completed base decode of that group in a full batch after loading (`GpuCrashReport=1`). With `--inspect-views --full-decode FINGERPRINT`, the test temporarily replaces environment UV reads with an index survey and writes zero UVs. Use it for diagnostics only. It checks each completed full batch for matching live position and UV views and in-range indices. A group can finish during loading, so inspection includes startup for PT and starts at the confirmed toggle for F2. This cannot verify sparse tile mappings. Use `--owned-uv` in place of `--inspect-views` for the typed read control. At command list close this reads a private, index-coded R16G16_FLOAT buffer. Earlier replays stay in index inspection mode. Require three verified values per stored triangle on each non-stale base control and at least one full control batch of the named group. Both modes distort materials. With `--trace-transfers` the harness keeps game UV reads off, records sparse-buffer events to `transfers-*.muv` in the run folder, and joins each base observation to its command list recording and submission. Run `tools/mesh_transfers.py OUT_DIR FINGERPRINT` to recheck the entire log including startup. The detailed events for that group are in `mesh-events.txt`. These are callback times. They cannot establish GPU completion or sparse tile mapping. On a GPU failure the script matches the first unfinished decode to the latest trail row for that list when its close had a single survey. Use a new output folder for each run.
- `tools/route_session.py` — A scripted run-around, measured: `OUT_DIR --route KEYS:SECONDS[@DX],...` (`@DX` = mouse px per 1/100 s, about 20 px a degree; `wait:S`); prints frame times and spikes per step, each stop and start of the scene's fit, and the ray tracing's "Frame spikes" lines. `--film NAME [--every N --scale N --crop X0,Y0,X1,Y1 --toggles ...]` films the route with the add-on's capturer (guards the drive's free space; a filmed run is not a timing run); `--look PNG` takes one picture. Only the first route after `game.py start` begins at the save's place.
- `tools/route_ab.py` — Arms of one route compared, run by turns: `OUT_DIR --arm NAME[:ini=SECTION:KEY=VALUE+off=PATH+fresh=PATH+noscs+notex+noanswers+plain+addon=FILE] ... [--runs 3]` (`fresh=PATH`: a file the game or our add-on keeps, none for the run, as `noanswers` for our shader answers) (`addon=FILE`: another build of our add-on for that arm, two builds by turns); each arm's changes to the installed ini and the game's folder are undone after its run (`--restore` after a killed batch). `--report` prints the table (stalls in ms, jitter as shares of the median; a run PresentMon recorded nothing of, the monitor off, by the ray tracing's "Frame spikes" lines) and where in the route each run's stalls fall; `--watch` adds the CPU sampler's watch and a trace of Windows' graphics kernel to each run (`--watch cpu`: the sampler alone); `--film FOLDER` films each run's route instead (`toggles=T` in an arm: the capture's toggles, `enabled=0` for the game's own lighting as the control). One arm's stall totals spread 2-3x from run to run: three runs or more an arm.
- `tools/installed_ini.py` — Reads or sets one key of the installed `FF7RebirthMods.ini`, keeping every other line and line ending.
- `tools/frame_spikes.py` — The one reader of the ray tracing's "Frame spikes" log line (a ten-second window's presents, the late ones, the slowest), for `route_session.py`, `route_ab.py` and `RayTracing/tools/spike_lines.py`; `check_contracts.py` holds it to the add-on's wording.
- `tools/test_session_tools.py` — Tests of the session tools' own decisions with no game and no Steam (whose game `game.py` may close, by a recorded Steam log; `route_ab.py`'s add-on swap and its report by the log); run by `check_fast.ps1`.
- `tools/crash_offset.py` — Lists the game's Application Error events and names an offset inside our add-on from the build's PDB.
- `tools/perf_session.py` / `tools/perf_report.py` — Interleaved PresentMon frame-time tests and summary tables.
- `tools/noise_session.py` — Temporal flicker/noise measurement with per-mod toggles.
- `tools/orbit_session.py` / `tools/orbit_faces.py` — Camera-orbit motion smear/lag capture and face-blotch analysis.
- `tools/framelimit_session.py` — Frame pacing / latency verification for `FrameLimit`.
- `tools/log_stalls.py` — Which of a route run's long frames have a ReShade log line in them, and how long the log's writes took (the time between two lines one thread writes back to back: RenoDX's pair for each new root signature): `RUN_DIR... [--over 10] [--slow 4]` on folders of `route_session.py` / `route_ab.py`.
- `tools/cpu_sampler.cpp` / `tools/cpu_profile.py` / `tools/cpu_symbols.py` — Sampling CPU profiler and PDB symbol breakdown for game + add-ons. `--threads 200` samples every thread (the default twelve busiest leave out pool threads that hold a lock), `--watch NAMES` records for the named threads what they wait for and which thread holds it.
- `tools/cpu_hitches.py` — A sampling made during a route, read frame by frame: `PREFIX RUN_DIR [--over MS] [--waits] [--budget] [--build DLL] [--game THREAD]` prints what each thread did inside the slow frames beside an ordinary frame, the watched threads' waits with the lock's holder, our add-on's time by callback, and the game's own functions on one thread (`--game "thread #0"`: the game thread). `tools/game_symbols.tsv` names the game's RVAs it has met (one build of the game).
- `tools/gpu_timer.cpp` — Dev-only ReShade add-on timing Shader Injector passes on GPU.
- `tools/shot_bands.py` / `tools/decode_png16.ps1` — Still-view texture-detail comparison and 16-bit HDR PQ PNG decoding.

## RenderDoc Capture & Analysis
- `tools/launch_rdc.ps1` / `tools/psopatch.py` / `tools/rdc_trigger.py` / `tools/wait_capture.sh` — Launch game under RenderDoc 1.47 (disabling the driver PSO cache and any local D3D12 proxy for the capture), trigger, and wait for `.rdc`.
- `tools/rdc.sh` — Run any RenderDoc Python script headless (`RDC_FILE=... RDC_OUT=... tools/rdc.sh <script>`).
- `tools/rdc_survey.py` / `tools/passes.py` — List draws/dispatches with bound resources and group them into passes.
- `tools/rdc_inspect.py`, `tools/rdc_events.py`, `tools/rdc_flow.py`, `tools/rdc_rootsig.py`, `tools/rdc_pixhist.py`, `tools/rdc_drawbox.py` — Inspect draw state, API calls, data flow, root signatures, pixel history, and screen bounds.
- `tools/rdc_bufdump.py`, `tools/rdc_texdump.py`, `tools/rdc_shaderdump.py`, `tools/rdc_thumb.py` — Extract raw buffers, textures, shader bytecode, and thumbnails.

## Game Executable & UE Asset Analysis
- `tools/disasm.py`, `tools/xref.py`, `tools/xref_addr.py`, `tools/callers.py`, `tools/cvar_refs.py`, `tools/memread.py` — Disassemble `ff7rebirth_.exe`, trace string/RVA xrefs and callers, locate CVars, and read live memory (read-only).
- `tools/ue_export/` (`Program.cs`), `tools/level_lights.py`, `tools/augment_lamps.py` — Export unversioned UE assets (using `gamedata/usmap`) and cross-check/augment off-screen level lights.
