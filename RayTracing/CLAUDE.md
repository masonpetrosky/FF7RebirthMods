# FF7RebirthRayTracing

For status read `docs/state.md` and `git log -n 10 --oneline`. Update the snapshot only at milestones or changes to the install or next goal. `docs/commit-map.txt` maps IDs from before the 2026-12-06 merge.

## Layout
- `src/`: ReShade add-on (`addon*.cpp`, `addon_state.hpp`), capture manager (`capture_*.cpp`), passes & HLSL — see `docs/map.md` for the full pass → hook → shader → test → INI table.
- `tests/`: Offline GPU tests on RenderDoc capture dumps (`gpu.hpp`, `textures.hpp`, `kalm_scene.hpp`, `rr_verify.cpp`).
- `docs/`: `map.md` (code & tool index), `state.md` (milestone status), `plan.md` (Stages 7–8; Stages 0–6 in `archive/plan-stages-0-6.md`), `recon.md` (evergreen renderer findings; Nov 2026 sessions in `archive/recon-sessions.md`), `rr-offline.md` (offline RR pipeline), `settings.md` (every setting the shipped ini leaves out, with its default), `archive/state-history.md`.
- `tools/`: Active verification & session scripts (`run_tests.sh`, `run_perf_tests.sh`, `verify_pt_offline.py`, `test_baseline.py`, `capture_run.py`, `step_costs.py`, `step_pictures.py`, `session_summary.py`, `run_f*.sh`). Reusable RenderDoc extractors live in `tools/rdc/`; historical Stage 0–6 scripts live in `tools/archive/`.
- `captures/` and `out/` lost dumps and images on 2026-12-14. Scripts, shaders, notes and small logs remain. Recapture for offline checks (`manifest.txt` uses absolute paths).

## Build & Verification
- `.\build.ps1 -Log build\compile.log [-Target <name>...]` builds the add-on and offline tests (or specific target(s)) with Ninja into `build\`.
- **Fast iteration (use while developing):**
  - Chapter 12's cabin: `../tools/cabin_sweep.py` over the sequence, `../tools/cabin_trial.py` for several estimates in one flight (`../tools/README.md`).
  - `python tools/rdc/replay_capture_set.py ../captures/guided-rt --log <new folder> [--player-profile]` (~14 min): those tests on the frames of 2026-12-23, or the modes' times on them.
  - `python tools/time_variants.py SPEC.py NAME [SCENE...] [--light FRAMES]`: ideas for the bounced light's shaders as lists of edits, timed or judged against the build in one process (under a minute for the four scenes). First find what a part costs by leaving it out, then write its replacement.
  - `bash tools/run_perf_tests.sh`: static DXIL check (`check_shaders.py --fail-on-f64`).
  - `bash tools/run_tests.sh --only <name[,name...]> [--gbv]` (Git Bash): run just the relevant test(s); `--list` prints all names.
  - `python tools/verify_pt_offline.py --dir <folder>` (see `docs/rr-offline.md`; `sh tools/rr_offline.sh <folder> <scene>` writes the folder): offline Path Tracing + DLSS-RR quality gates (`build/rr_verify.exe` across `8760`, `8760_move`, `9367`, `8775`, `7739`).
- **Final gate (~3 min)** Run `bash tools/run_tests.sh --gbv` (tests whose captures are gone are skipped by name) before committing changes to `RayTracing/src/` or shaders. Compare against the saved baseline with `tools/test_baseline.py diff`. (`docs/state.md`: fixtures, coverage).
- **GPU tests and timings** Close the game first (`tools/no_game.sh`) and run one job at a time across all agents. GPU contention invalidates timings.

## In-Game Verification
- Install with `..\tools\install.ps1 -Lighting`.
- **Focus** Bring the game forward once. Never fight for focus or send Esc. Background play drops to 10–18 fps and ignores synthetic input (`tools/capture_run.py` exits 2). Use `../tools/perf_session.py`'s `tap`.
- **Whole-frame performance:** Judge performance by **total frame time** (`..\tools\perf_session.py`, `tools/step_costs.py --presentmon`), not just our pass timers; check whether skipped game passes still run underneath.
- **Automated confirmation:** Validate shader/lighting changes offline first when covered by captures, and confirm in-game changes via automated captures/logs (`capture_run.py`, `step_pictures.py`, `orbit_session.py`, `GlossyMotionLog`) rather than asking the user for manual A/B.
- **Path verification:** Before tuning a pixel path, verify in game (F24 / depth check) that those pixels actually enter that path (captures without `casters.txt`, like 8760, include non-casters offline).

## Measuring & Rules (from the play notes of 2026-12-08; findings in `docs/recon.md`)
- **All of it, at full size:** No film passes on a shrunken sheet: that only finds the moment. Score whole pictures with `../tools/chapter_tour.py grain`, `dots` and `faces`, look at the worst places and pieces of the rest at full size, 1200 pixels wide at most, walls and ceilings too, in motion, and say what was not seen. One whole run a mode: no switching in a cutscene (the user, 2026-12-29). Run nothing heavy beside a film.
- **A/B inside one frame:** Show a change on every other square of the picture (`pt_debug` 4096 / 8192, `tools/film.py --squares`) and keep a ledger of the light it keeps against the light traced (`tools/glossy_light.py`): a clamp or a temporal mean is judged by the light it removes and at a change of light, a change detector first in steady light. Compare builds only from the first route after a game start (the save's place), filmed once the game's loading has settled (`../tools/game.py start --settle`).
- **Timing:** A film slows the game and writes to the disk: time frame spikes with an unfilmed route on the user's own ini, three runs or more an arm by turns and nothing else of ours running (`../tools/route_ab.py`: one arm's stall totals spread 2-3x from run to run; `../tools/log_stalls.py`, `tools/spike_lines.py`); a long frame with nothing of ours in it is read from the game's threads (`../StreamingFix/docs/recon.md`), not left as "the game's". Time offline in paired rounds: two builds by turns from kept executables (`PROBES_TEST=<exe>`), in game `../tools/route_ab.py --arm old:addon=<file>`.
- **Against the reference:** `probes_test --pt-reference` (`docs/rr-offline.md`) judges the path-traced light by the tests' path tracer.
- **Light that arrives:** Judge a fade by each tile against the settled picture, with the game's own lighting as the control (`tools/tile_ratio.py`); a lamp new to our list is judged against the view before, not faded in by rule. A flash is looked for on a clean patch through a long rest (`../tools/route_ab.py --film`, a 12 s wait: the wall's came 3.2 s in), and the tiles that hold still and keep their pattern are counted apart from the people (`tile_ratio.py`'s pattern-held column).
- **The scene's cuts:** Every pass is surveyed every 5 frames (`SurveyEvery`), and until its material's tile lands a mesh takes its colour from the G-buffer where the game shows it (`src/learned_albedo.hlsli`): the grey of a material not captured is brighter than most of the game's. A mesh cut that is only coarser than the one in use is taken late (`CoarsenFrames`): what is looked at again still has its finer meshes. A build that changes a default changes the installed ini's own line too where it has one (a key it lacks takes the code's default; by bytes, the file has lines of two endings).
- **What the game does not show:** A camera ray "as the game shows" (`TraceSceneAsSeen`) starts at the game's near plane and passes cut-out surfaces, culled faces, characters and props nearer than the scene depth. At a fit drop read the manager's note first: it names what stood in the way and how far.
- **What the game blurs before Ray Reconstruction** needs RR's guide (skin's subsurface pass, with more rays; the depth of field) or to come after it (the motion blur, `src/motion_blur.hpp`), not a filter of ours. What runs after RR has no upscaler to average its grain: no random samples there.
- **The game's buffers are single-frame memory:** Read what a later step needs while the game has it bound (the environment's origin), and run a kept mesh pass survey before the game's next compute dispatch (its shadow batches refill one work list).
- **The user's rulings:** Goal since 2026-12-27: a game that looks made for path tracing: `docs/look.md` (rules, checks),
  as built recon.md, "Light from real sources alone". Since 2026-12-28: **the artists' bake is used for nothing**, not as light,
  level, limit or sign of what is indoors ("It's absurd that you're still using the artist's bake"); every light has a
  source that is really there and may be as strong as it would really be (lamps, fires, the sun, not only the game's
  values); what no light reaches stays dark ("not to make a part of a buggy that should be black be not black"). Who wants
  the artists' light uses the ambient occlusion and shadows alone. DLSS Ray Reconstruction is the one denoiser, none of our own
  (2026-11-20). A feedback loop (reuse from frame to frame, as ReSTIR's) runs hundreds of frames offline before any
  in-game test, judged by its frames, not its counters.
- **GPU faults:** `GpuCrashReport=1` (the default) names our step, 2 the very draw (0.35 ms; `src/gpu_crash.hpp`); the System log's `nvlddmkm` events 13 / 153 date them.
