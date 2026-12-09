# FF7RebirthMods

All FINAL FANTASY VII REBIRTH mods in one repository. Each mod can ship standalone or as part of the combined add-on (`Combined/`).

## Layout
| Folder | What it is |
|---|---|
| `VegetationAndHairFix/` | ReShade add-on: undithered foliage, soft-edged hair and fur |
| `NpcMotion/` | ReShade add-on: NPC motion vectors, DLSS, DLSS-G Preset B & Ray Reconstruction (`docs/recon.md` = main renderer log) |
| `Anisotropic/` | ReShade add-on: 16x anisotropic filtering |
| `FrameLimit/` | ReShade add-on: unified display-frame limiter (including frame gen) |
| `TextureUpscaler/` | Python: AI texture upscaling into a `~mods` IoStore package |
| `RayTracing/` | ReShade add-on: ray-traced & path-traced lighting for DLSS RR — read `RayTracing/CLAUDE.md` then `RayTracing/docs/state.md` |
| `Combined/` | Combined add-on `FF7RebirthMods.addon64` bundling all five ReShade parts (`docs/one-addon.md`) |
| `common/` | Shared C++ (`part.hpp`, `addon.hpp`, `dxc.hpp`, `layouts.hpp`, `game_code.hpp`, `links.hpp`; static lib `ff7r_common`) |
| `third_party/` | ReShade, ImGui, DXIL hash; git-ignored: DLSS SDK (`tools/fetch_dlss_sdk.ps1`), DXC (`tools/fetch_dxc.ps1`), RTXDI docs |
| `tools/` | Repo-wide scripts (`tools/README.md` = full index): install (`install.ps1`), pre-flight (`check_fast.ps1`), RenderDoc (`launch_rdc.ps1`, `rdc.sh`, `rdc_*.py`), exe analysis, perf/noise/orbit, CPU profiling, `load_trace` |
| `docs/` | Repo-wide docs: `one-addon.md`, `keys.md` (key registry — check before adding a key), `history.md` |
| `captures/`, `gamedata/` | Git-ignored RenderDoc captures (keep in place, multi-GB) and unpacked game configs |

## Build, Lint & Package
- Each ReShade mod is a CMake object library `<Mod>Part` + `src/dll_main.cpp` (`ff7r::PartsMain`); `Combined/` links all five parts.
- `.\build.ps1` builds everything into `build\<Mod>\`; `.\build.ps1 <Target>... [-Log build\compile.log] [-Config Debug]` builds specific targets (with compact error-only output when `-Log` is passed). RayTracing's offline tests build via `RayTracing\build.ps1 [-Target <name>...] [-Log build\compile.log]` into `RayTracing\build\`.
- `.\lint.ps1 -Changed` (~2 s) checks modified Python (`ruff`, `pyrefly`), C++/HLSL (`clang-format`), and repo contracts (`tools/check_contracts.py`); omit `-Changed` for the full repo, add `-Fix` to auto-fix, `-Tidy` for `clang-tidy`, or `-Paths ...` to target specific files.
- `.\tools\check_fast.ps1 [-Build]` (~10 s, safe while the game is open) runs lint + contracts, `TextureUpscaler` format tests, CPU C++ tests (`rr_preset_test`, `bias_routine_test`, `flat_table_test`, `pass_times_test`), `load_trace` add-on lifecycle tests (`tools/test_load_trace.py`), and static DXIL checks (`check_shaders.py --fail-on-f64`).
- `.\package.ps1 <Mod>` or `.\package.ps1 Combined` writes `dist\FF7Rebirth*.zip` (bundles pinned `dxcompiler.dll` and DLSS licence where needed; `Combined` ships with RayTracing `Load=0` until launch).
- Releases: bump `VERSION` in `CMakeLists.txt`, update `docs/release-notes.md`, commit, tag `<Mod>-v<version>` (or `Combined-v<version>`), push tag for CI. Every public release action (GitHub publish, Nexus upload/edit) requires user OK. Combined 0.1.0 stays a draft until ray tracing + path tracing launch together (`docs/one-addon.md` step 5).

## Working on the Game
- **Win64 folder:** `C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`.
- **Installing:** Use `.\tools\install.ps1 [-Build] [-StopGame] [-Tag <label>]` (game locks loaded add-ons; the script verifies the game is closed, backs up the existing `FF7RebirthMods.addon64` to `..\..\Backups\FF7Rebirth\`, preserves `FF7RebirthMods.ini`, and appends to `install-log.txt`). Always install test builds as `Combined`, not standalone next to it (`FF7RebirthMods.addon64` + `FF7RebirthMods.ini` with `ImportedOldInis=1`).
- **Driving game sessions:** Close the game yourself when needed, install, launch, run the session, and close any game you started when done. Never ask the user to close the game; leave alone a game the user launched to play.
- **Co-installed in Win64:** ReShade 6.8 (`dxgi.dll`, `ReShade.ini`), RenoDX HDR (`renodx-ff7rebirth.addon64`), SCSKiller (`d3d12.dll`, disabled by `tools\launch_rdc.ps1` for RenderDoc 1.47).
- **Keys & Perf:** Check `docs/keys.md` before adding a key (avoid F10, F12, 228). Use `tools/perf_session.py` + `tools/cpu_profile.py` (ensure PresentMon `PresentMode` is `Hardware: Independent Flip`).
- **Harness friction:** If you hit a broken tool path, stale ini key, or environment papercut during a session, append a short note to `docs/harness-issues.md` instead of silently working around it.
