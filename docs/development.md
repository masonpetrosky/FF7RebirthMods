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
Windows CI uses the same native inventory. Release tags must pass both CI jobs before publication.

## Offline lighting

With the game closed, build in `RayTracing` using `./build.ps1`. From that folder in Git Bash run
`bash tools/run_tests.sh --gbv`, then `python tools/test_baseline.py diff`. Review differences
against the prior build before replacing any baseline. Use `--only name` for iteration.
A pass establishes the assertions in those cases. Renderer startup, frame pacing, image quality
and exit still need live checks.

The [case inventory](../RayTracing/tools/gpu_cases.txt) distinguishes required checks from
historical captures. The runner fails if a required check disappears. Archived cases run
when their inputs exist. The full run records names in `build/test_output/executed.list`.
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
