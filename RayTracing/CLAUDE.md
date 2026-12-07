# FF7RebirthRayTracing

Ray-traced and path-traced lighting for FINAL FANTASY VII REBIRTH (part of `FF7RebirthMods` since 2026-12-06; `docs/commit-map.txt` maps pre-merge IDs). Read `docs/state.md` first and update it at the end of every session, install, or build. Keep entries in `docs/plan.md` and `docs/recon.md` short plain prose (result + deciding numbers first, no bold or per-run tables).

## Layout
- `src/`: ReShade add-on (`addon*.cpp`, `addon_state.hpp`), capture manager (`capture_*.cpp`, `capture_manager.hpp`), passes & HLSL (`local_shadow.hlsl`, `direct_light.hlsli`, `lamp_grid.hlsli`, `probes.hlsl`, `reflections.hlsl`, etc.), `view_layout.h`.
- `tests/`: Offline GPU tests on RenderDoc capture dumps (`gpu.hpp`, `textures.hpp`, `fake_*.hpp`, `kalm_scene.hpp`).
- `docs/`: `state.md` (current status), `plan.md` (Stages 7–8; Stages 0–6 in `archive/plan-stages-0-6.md`), `recon.md` (renderer findings), `rr-offline.md` (offline RR harness), `archive/state-history.md`.
- `tools/`: Capture/recon scripts (`..\tools\rdc.sh`), `run_tests.sh`, `test_baseline.py`, `session_summary.py`, `direct_light.py`.
- `captures/`: Git-ignored capture dumps (`manifest.txt` uses absolute paths).

## Build & Offline Tests
- `.\build.ps1 -Log build\compile.log` builds the add-on and all offline tests with Ninja into `build\`.
- `bash tools/run_tests.sh --gbv` (use Git Bash on Windows) runs all offline tests under GPU-based validation — every commit must pass `--gbv`.
- `bash tools/run_perf_tests.sh` runs static DXIL efficiency checks (`tools/check_shaders.py --fail-on-f64`) and serial offline GPU timing without the debug layer.
- `tools/test_baseline.py save|diff` saves/compares passing runs (ignoring timings). Two bounce-cache lines in `probes` vary slightly run-to-run (±0.001 at percentile, ±0.03% on tiles).
- **Never run offline tests or timings while the game is running** (`tools/no_game.sh` enforces this).
- Key offline suites:
  - Kalm whole view: `probes_test --more-chains` (9 chains, 97.7% pixel depth match). Cruise ship market (7739): `tools/dump_f7739.sh`.
  - Direct light & ReSTIR DI (Stage 7, builds 66–67): `direct_light_test --direct` (9367) + `tools/direct_light.py 9367 --hlsl` (both in `run_tests.sh`).
  - Offline Ray Reconstruction: see `docs/rr-offline.md`.

## In-Game Testing Rules
- Same install/backup/drive-it-yourself rules as root `CLAUDE.md`.
- Never fight the user for foreground; bring the game forward once before input (`tools/capture_run.py`). Observe via one-frame ffmpeg grabs and `..\tools\perf_session.py`'s `tap` (never computer-use Esc).
- Judge performance by **total frame time** (`..\tools\perf_session.py`, `tools/step_costs.py --presentmon`), not just our pass timers; check whether skipped game passes still run underneath.
- Test offline first (including offline RR), then confirm in game via recordings/logs (`orbit_session.py`, `tools/step_pictures.py`, `GlossyMotionLog`), never asking the user for manual A/B.
- Before tuning a pixel path, verify in game (F24 / depth check) that those pixels actually enter that path (captures without `casters.txt`, like 8760, include non-casters offline).
