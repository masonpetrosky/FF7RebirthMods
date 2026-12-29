# FF7RebirthMods

**Now (2026-12-27):** Combined 0.3.0 ships without the lighting (the user: "if the lighting isn't way better in
exchange for a way lower frame rate, then what we're providing isn't useful"): five parts, finished and private; it goes
public only on the user's word. `HANDOFF.md` has what is open and what lies only on this PC. For ReShade 6.9.1 with full
add-on support. The lighting is a development build (`FF7RebirthModsLighting`), wanted in a release after all (the same
evening) under a new goal: the game as if designed around path tracing and ray tracing. **Nothing of ours goes by the
artists' bake**, no level, no limit, no sign of what is indoors (the user, 2026-12-28)
(`RayTracing/docs/look.md`: rules and checks). Its two modes are exclusive, have one look and rely on DLSS Ray
Reconstruction. Keep `ExperimentalLighting=0`. Leave the public 0.1.0-exp1 experiment, the 0.1.0 draft and standalone listings alone. See the
[installation guide](Combined/INSTALL.txt), [the lighting's](RayTracing/docs/setup.txt) and its [test notes](RayTracing/docs/state.md).

All FINAL FANTASY VII REBIRTH mods in one repository. Each mod can ship standalone or as part of the combined add-on (`Combined/`). Project handoff: `HANDOFF.md`.

## Layout
| Folder | What it is |
|---|---|
| `VegetationAndHairFix/` | ReShade add-on: undithered foliage, soft-edged hair and fur |
| `NpcMotion/` | ReShade add-on: NPC motion vectors, DLSS, DLSS-G Preset B & Ray Reconstruction (`docs/recon.md` = main renderer log) |
| `Anisotropic/` | ReShade add-on: 16x anisotropic filtering |
| `FrameLimit/` | ReShade add-on: unified display-frame limiter (including frame gen) |
| `StreamingFix/` | ReShade add-on: the engine keeps its upload pages and ReShade's log goes through the file cache, so no long frames while the game streams; no rare crash at the start (`docs/recon.md` = how each was found) |
| `TextureUpscaler/` | Python: AI texture upscaling into a `~mods` IoStore package |
| `RayTracing/` | ReShade add-on: ray-traced & path-traced lighting for DLSS RR — read `RayTracing/CLAUDE.md` then `RayTracing/docs/state.md` |
| `Combined/` | Combined add-on `FF7RebirthMods.addon64` bundling five ReShade parts, and a development build with `RayTracing/` too (`docs/one-addon.md`) |
| `common/` | Shared C++ (`part.hpp`, `addon.hpp`, `adapter.hpp`, `background.hpp`, `dxc.hpp`, `layouts.hpp`, `game_code.hpp`, `key_name.hpp`, `method_hook.hpp`, `recent.hpp`, `links.hpp`; static lib `ff7r_common`) |
| `third_party/` | ReShade, ImGui, DXIL hash; git-ignored: DLSS SDK (`tools/fetch_dlss_sdk.ps1`), DXC (`tools/fetch_dxc.ps1`), RTXDI docs |
| `tools/` | Repo-wide scripts (`tools/README.md` = full index): install (`install.ps1`), pre-flight (`check_fast.ps1`), RenderDoc (`launch_rdc.ps1`, `rdc.sh`, `rdc_*.py`), exe analysis, perf/noise/orbit, CPU profiling, `load_trace` |
| `docs/` | Repo-wide docs: `one-addon.md` (its step 5: the release), `keys.md` (key registry — check before adding a key), `history.md`, `shelved/` (experiments as patches) |
| `private/` | Git-ignored, this PC only: notes and scripts not for a public repository (`private/README.md`) |
| `captures/`, `gamedata/` | Git-ignored RenderDoc captures and frame dumps (multi-GB; emptied 2026-12-14 to free disk space: the capture files are gone, the scripts, shaders and notes beside them stay, so capture again before reusing one) and unpacked game configs |

## Build, Lint & Package
- Each ReShade mod is a CMake object library `<Mod>Part` + `src/dll_main.cpp` (`ff7r::PartsMain`); `Combined/` links them twice: `FF7RebirthMods` (the release, no lighting, `build\Combined\`) and `FF7RebirthModsLighting` (all six, `build\CombinedLighting\`).
- `.\build.ps1` builds everything into `build\<Mod>\`; `.\build.ps1 <Target>... [-Log build\compile.log] [-Config Debug]` builds specific targets (with compact error-only output when `-Log` is passed). RayTracing's offline tests build via `RayTracing\build.ps1 [-Target <name>...] [-Log build\compile.log]` into `RayTracing\build\`.
- `.\lint.ps1 -Changed` (~2 s) checks modified Python (`ruff`, `pyrefly`), C++ (`clang-format`), and repo contracts (`tools/check_contracts.py`); omit `-Changed` for the full repo, add `-Fix` to auto-fix, `-Tidy` for `clang-tidy`, or `-Paths ...` to target specific files.
- `.\tools\check_fast.ps1 [-Build]` (~10 s, safe while the game is open) runs lint + contracts, `TextureUpscaler` format tests, CPU C++ tests (`command_list_test`, `rr_preset_test`, `bias_routine_test`, `heap_views_test`, `flat_table_test`, `lighting_profile_test`, `pass_times_test`, `background_test`, `pipeline_recipe_test`, `recent_test`, `method_hook_test`, `shader_memory_test`, `log_file_test`), the searches in the game's executable where it is installed (`frame_limit_test`, `streaming_fix_test`), `load_trace` add-on lifecycle tests (`tools/test_load_trace.py`), and static DXIL checks (`check_shaders.py --fail-on-f64`).
- `.\package.ps1 <Mod>` or `.\package.ps1 Combined` writes `dist\FF7Rebirth*.zip` (bundles pinned `dxcompiler.dll` and DLSS licence where needed; `Combined` checks the archive with `tools/check_combined_package.ps1`).
- Keep builds private until the user approves a release. Source pushes are authorized. The release's steps: `docs/one-addon.md`, step 5.

## Working on the Game
- **Win64 folder:** `C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`.
- **Installing:** Use `.\tools\install.ps1 [-Build] [-Lighting] [-StopGame] [-Tag <label>]` (`-Lighting` for anything about the lighting; game locks loaded add-ons; the script verifies the game is closed, backs up the existing `FF7RebirthMods.addon64` to `..\..\Backups\FF7Rebirth\`, preserves `FF7RebirthMods.ini`, and appends to `install-log.txt`). Always install test builds as `Combined`, not standalone next to it (`FF7RebirthMods.addon64` + `FF7RebirthMods.ini` with `ImportedOldInis=1`).
- **Driving game sessions:** Close the game yourself when needed, install, launch, run the session, and close any game you started when done, start to close in one command (`tools/game.py start --settle 45`, `tools/route_session.py`, `tools/game.py close`), so a run that fails cannot leave it open. Never ask the user to close the game; leave alone a game the user launched to play. A session's test keys in the installed ini are taken out at its end, the user's own settings back (the user, 2026-12-09; `tools/installed_ini.py` shows the differences from the backup); `GpuCrashReport=1` stays on since 2026-12-13 to name the next GPU fault, the user's play included.
- **Saves:** `game.py start` keeps a copy of every save file and `close` puts back whatever a session wrote or made (the game autosaves into slot 000, the user's, and the title's Continue uses the newest timestamp stored inside a save). A place worth keeping is copied from `build/saves_kept/session-*` into `build/test_saves/<place>.sav` by hand, and `game.py start --save build/test_saves/<place>.sav` brings it in as a free slot from 28 for one session and opens it by the time inside it (`close` removes the temporary slot). After a crash the game has already ended: `close --put-back`. Treat every installed slot as the user's. Slot 27 now holds Chapter 5 progress. Do not delete it or follow the obsolete removal note in the old backup. For Chapter Selection, temporarily stage `build/test_saves/cleared_ship.sav` (from the approved Nexus 314 backup) in a free slot.
- **On the game's threads (every part):** No log line or ini write from a game callback: post it to the part's `ff7r::BackgroundQueue` (`common/background.hpp`, contract-checked; ReShade writes through to the disk, 5-30 ms while the game streams, and writes to its one file queue: a background line of ours also delays another add-on's line on a game thread. Streaming Fix's `CachedLog` takes the wait out, but no part may count on it being loaded). Ask what a shader's bytes decide through `ff7r::Dxc` / `ff7r::ContainsName` (`common/dxc.hpp`: remembered by the container's digest, and kept from one game start to the next by `KeepAnswers`), under a `Dxc::Scope` in a creation callback.
- **Launch testing.** Test the current build with ReShade 6.9.1 full add-on support and the dedicated RenoDX HDR add-on (game/UI white 203 nits, peak 1000, film grain off). `tools/game.py start --plain --save build/test_saves/ch12_bronco_start.sav` opens that save through Load Game. Verify the location or the flight's camera cuts before comparing runs. Use `tools/game.py close --put-back` and verify save hashes.
- **Keys & Perf:** Check `docs/keys.md` before adding a key (avoid F10, F12, 228). Use `tools/perf_session.py` + `tools/cpu_profile.py` (ensure PresentMon `PresentMode` is `Hardware: Independent Flip`).
- **Harness friction:** If you hit a broken tool path, stale ini key, or environment papercut during a session, append a short note to `docs/harness-issues.md` instead of silently working around it.
