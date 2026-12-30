# Development guide

Start with [the build instructions](../README.md#building). The [handoff](../HANDOFF.md)
lists the next investigations and points to local-only resources. Keep test saves, captures,
SDK downloads, game assets and private releases outside Git.

## Choose the change

| If you are changing | Start here | Check |
|---|---|---|
| One add-on | Its `src`, `config` and `CMakeLists.txt` | Standalone and Combined builds, load and unload |
| Shared settings or lifecycle | [Part](../common/part.hpp), [queue](../common/background.hpp), [registration](../common/addon.hpp) | Background queue, migration and lifecycle tests |
| Lighting | [Pass map](../RayTracing/docs/map.md), [appearance rules](../RayTracing/docs/look.md), [current status](../RayTracing/docs/state.md) | Offline lighting, then the affected scene |
| NPC Motion | [Source map](../NpcMotion/CLAUDE.md), [bone history](../NpcMotion/src/bone_history.hpp) | `bone_history_test` for pose reuse across game frames and generated presents, `fg_ui_alpha_test` for HDR UI |
| Vegetation and hair | [Source map](../VegetationAndHairFix/CLAUDE.md), [patch queue](../VegetationAndHairFix/src/patch_worker.hpp) | `patch_worker_test` for startup and retirement, `softedges_test` for GPU compositing |
| Game sessions | [Shared tools](../tools/README.md), [session rules](../CLAUDE.md#working-on-the-game) | Session tool tests and restoration hashes |
| Texture output | [Texture pipeline](../TextureUpscaler/README.md) | Format and rollback tests |
| Packaging | [Combined release procedure](one-addon.md), [install guide](../Combined/INSTALL.txt) | Validate both ZIP variants |

## Verification

Run from the repository root in PowerShell 7 with the Visual Studio C++ toolchain, Python, Ruff,
Pyrefly and clang-format available. See [Windows CI](../.github/workflows/build.yml) for the SDK acquisition steps.

```powershell
./tools/fetch_dlss_sdk.ps1 -BuildOnly
./tools/fetch_dxc.ps1
./lint.ps1
./tools/check_fast.ps1 -Build
```

Full lint checks all first-party C++ sources and Python. Preflight uses changed Python files,
builds the shared [CPU inventory](../tools/cpu_tests.ps1), checks the add-ons against a
stand-in ReShade and examines compiled shaders. It does not launch the game.
The installed executable adds three read-only compatibility checks. For the session and
analysis tests set `FF7REBIRTH_PYTHON` to an interpreter with NumPy, SciPy, Pillow and OpenCV.
Windows CI uses the same native inventory. `python tools/tests/test_load_trace.py --targets` lists
the harness, both Combined variants and all six standalone add-ons. Missing outputs or stale
Ninja inputs fail the load checks. Rebuild with `./tools/check_fast.ps1 -Build`. Windows also
runs installer rollback tests in a temporary directory. CI runs synthetic marker tests on Linux. Windows CI runs [the analysis suites](../tools/tests/test_analysis.py) in an isolated Python environment.
Release tags must pass both CI jobs before publication. The separate tag runner repeats the
load tests on its own builds, keeps the selected binary's pre-test SHA-256 through packaging
and publishes only the named tag ZIP.

### Renderer checks without the game

On Windows, `./tools/check_fast.ps1 -Build` includes the native capture and device startup tests.
On Linux, run `bash tools/tests/test_portable.sh` for renderer, NPC bone history and patch worker tests from the repository root with a C++20
compiler and pthreads. Set `CXX` to select another compiler. These tests use synthetic keys,
pipeline handles and frame numbers. The renderer test switches devices one present apart and checks that the second inherits no light source or pass timestamps. They need no SDK downloads or capture files.

See the [runtime ownership table](../RayTracing/docs/map.md#runtime-ownership) before adding
shared state. Keep writable counters in the pass that records them. A reporting function
reads each counter independently, so a set of readings can span concurrent draw calls.

## Independent assessment

Use the [engineering review rubric](review-rubric.md) for a consistent, clean-context assessment of a commit.

## Add-on inventory

[Combined/parts.csv](../Combined/parts.csv) lists standalone parts in registration order and their INI paths.
Both CMake entry points, packaging and CI use it. The `release` parts ship individually and in Combined.
The `lighting` parts join only the development variant of Combined and build standalone for testing.
When adding a part, update its registration, package allowlist and independent load expectations.
Run `python tools/check_contracts.py` to check these against the inventory.

## Session recovery

Start, close and recovery share a Windows mutex keyed by the profile roots. A competing runner stops
before staging. The replay and RenderDoc wrappers hold the mutex throughout their session.
If Steam is still starting or a launch has just completed, recovery keeps the marker and backup.
Let the launch resolve, then retry `python tools/game.py close --put-back` only if the session is yours
and nobody has played since. An unlogged request can keep recovery pending for 90 seconds.

The Windows runner keeps original saves and session copies separately. A conflicting write or interrupted
swap can leave a `.ff7restore` file beside a save. Keep the game closed and copy both versions and the
session backup somewhere safe before resolving the conflict. Check the session marker and compare hashes
before moving the displaced file out of the profile and retrying recovery.

Combined startup retries standalone settings migration on a failed read or write. It sets
`ImportedOldInis` only after all parts finish. Leave the standalone files in place for a retry.

## Installer recovery

Use PowerShell 7 with the game closed. `tools/install.ps1 -WithDxc -WhatIf` previews the two
targets. The real install stages each file beside its destination, verifies SHA-256 and saves
each existing file before replacing either. `tools/tests/test_install.ps1` exercises the same routine
in a temporary directory. Successful installations record a backup directory or `none` in
`install-log.txt` under `../../Backups/FF7Rebirth` relative to this repository.

Each rename is atomic. An exception triggers rollback, but a killed process can leave a mixed
pair before logging. In that case keep the game closed and inspect the timestamped backup
directory. Restore `FF7RebirthMods.addon64` into the game's Win64 folder and `dxcompiler.dll`
into its `FF7RebirthMods` subfolder if backed up. Remove only files confirmed newly installed.

## Offline lighting

With the game closed, build in `RayTracing` using `./build.ps1`. From that folder in Git Bash run
`bash tools/run_tests.sh --gbv && python tools/test_baseline.py diff`. Review differences
against the prior build before replacing any baseline. Use `--only name` for iteration.
A pass establishes the assertions in those cases. Renderer startup, frame pacing, image quality
and exit still need live checks.

For a checkout without game data, build as above and run `bash tools/run_tests.sh --synthetic --gbv`.
Use `--synthetic --list` to see the 20 self-contained cases. They include generated mesh selection, mesh decoding with stale and corrupt inputs, and
subsurface lighting with known answers. This mode skips optional scene comparisons for lamps, sun maps
and motion blur. Logs go to `build/synthetic_output`, leaving the full baseline comparison intact.
The full gate also requires mist, both prop mask scenes, strands and draw pipeline inputs.

The [case inventory](../RayTracing/tools/gpu_cases.txt) distinguishes required checks from
historical captures. The runner fails if a required check disappears. Archived cases run
when their inputs exist. The full run records names in `build/test_output/executed.list`.
To update a reviewed run, use `python tools/test_baseline.py save`. It checks required cases and
the exact output list, then verifies a staged copy before swapping directories. If interrupted with
only `<mode>.previous` present, rename it back to `<mode>` before comparing. If both exist, review
both before moving the previous copy aside. The regression tests run in temporary folders with
`python tools/test_baseline_status.py`.

Preserve these current fixture families when cleaning local capture storage.

| Repository-relative location | Tests or evidence |
|---|---|
| `captures/guided-rt` | Costa prop masks, cabin fur, pipeline classification and [scene replay](../RayTracing/docs/lighting-tests.md#replaying-the-december-23-captures) |
| `captures/sun-map` | Street and beach shadow projections |
| `captures/gate-shine/mist` | Mist at the mine gate |
| `captures/motion_blur/game` | Optional comparison with original blur shaders |
| `RayTracing/captures` | Lamp inputs and remaining historical extraction data |

[Extraction scripts](../RayTracing/tools/rdc) and [test commands](../RayTracing/tools/run_tests.sh)
give the exact arguments. Recreate missing inputs from local recordings. Do not distribute game data.

## Maintaining the project

Register new portable CPU tests in the shared inventory, GPU tests in the lighting inventory
and new tools in the relevant index. Keep current work in the handoff and put completed
experiments in dated records. The [December archive](handoff-20261229.md) preserves prior
builds, measurements and recovery instructions.
