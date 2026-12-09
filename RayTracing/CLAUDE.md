# FF7RebirthRayTracing

Ray-traced and path-traced lighting for FINAL FANTASY VII REBIRTH (`docs/commit-map.txt` maps pre-merge commit IDs from before 2026-12-06). Check `docs/state.md` and `git log -n 10 --oneline` for current status; update `docs/state.md` only at milestones or when the installed build or next goal changes (git history tracks per-build changes).

## Layout
- `src/`: ReShade add-on (`addon*.cpp`, `addon_state.hpp`), capture manager (`capture_*.cpp`), passes & HLSL — see `docs/map.md` for the full pass → hook → shader → test → INI table.
- `tests/`: Offline GPU tests on RenderDoc capture dumps (`gpu.hpp`, `textures.hpp`, `kalm_scene.hpp`, `rr_verify.cpp`).
- `docs/`: `map.md` (code & tool index), `state.md` (milestone status), `plan.md` (Stages 7–8; Stages 0–6 in `archive/plan-stages-0-6.md`), `recon.md` (evergreen renderer findings; Nov 2026 sessions in `archive/recon-sessions.md`), `rr-offline.md` (offline RR pipeline), `archive/state-history.md`.
- `tools/`: Active verification & session scripts (`run_tests.sh`, `run_perf_tests.sh`, `verify_pt_offline.py`, `test_baseline.py`, `capture_run.py`, `step_costs.py`, `step_pictures.py`, `session_summary.py`, `run_f*.sh`). Reusable RenderDoc extractors live in `tools/rdc/`; historical Stage 0–6 scripts live in `tools/archive/`.
- `captures/`: Git-ignored capture dumps (`manifest.txt` uses absolute paths).

## Build & Verification
- `.\build.ps1 -Log build\compile.log [-Target <name>...]` builds the add-on and offline tests (or specific target(s)) with Ninja into `build\`.
- **Fast iteration (use while developing):**
  - `bash tools/run_perf_tests.sh` (~15 s): static DXIL check (`check_shaders.py --fail-on-f64`) + serial offline GPU timings.
  - `bash tools/run_tests.sh --only <name[,name...]> [--gbv]` (Git Bash): run just the relevant test(s); `--list` prints all names.
  - `python tools/verify_pt_offline.py --dir <folder>` (see `docs/rr-offline.md`): offline Path Tracing + DLSS-RR quality gates (`build/rr_verify.exe` across `8760`, `8760_move`, `9367`, `8775`, `7739`).
- **Final gate (~4.5 min):** Run `bash tools/run_tests.sh --gbv` (31 tests under GPU-based validation) before committing changes to `RayTracing/src/` or shaders; compare against the saved baseline with `tools/test_baseline.py diff` (two bounce-cache lines in `probes` vary slightly run-to-run: ±0.001 at percentile, ±0.03% on tiles).
- **Single-GPU serialization:** Close the game before running offline GPU tests or timings (`tools/no_game.sh` enforces this because GPU contention invalidates timings), and serialize GPU test/benchmark runs rather than running them in parallel across sub-agents.

## In-Game Verification
- Install via `..\tools\install.ps1` and follow root `CLAUDE.md` session rules.
- **Focus etiquette:** Bring the game forward once before input (`tools/capture_run.py`) and never fight the user for foreground or send computer-use Esc — when backgrounded, the game drops to 10–18 fps and drops synthetic keys (`capture_run.py` exits 2 if focus was lost). Observe via one-frame ffmpeg grabs and `..\tools\perf_session.py`'s `tap`.
- **Whole-frame performance:** Judge performance by **total frame time** (`..\tools\perf_session.py`, `tools/step_costs.py --presentmon`), not just our pass timers; check whether skipped game passes still run underneath.
- **Automated confirmation:** Validate shader/lighting changes offline first when covered by captures, and confirm in-game changes via automated captures/logs (`capture_run.py`, `step_pictures.py`, `orbit_session.py`, `GlossyMotionLog`) rather than asking the user for manual A/B.
- **Path verification:** Before tuning a pixel path, verify in game (F24 / depth check) that those pixels actually enter that path (captures without `casters.txt`, like 8760, include non-casters offline).
