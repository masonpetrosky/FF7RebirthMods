# Development guide

Start with [the build instructions](../README.md#building). The [handoff](../HANDOFF.md)
lists the next investigations and points to local-only resources. Keep test saves, captures,
SDK downloads, game assets and private releases outside Git.

## Choose the change

| If you are changing | Start here | Check |
|---|---|---|
| One add-on | Its `src`, `config` and `CMakeLists.txt` | Standalone and Combined builds, load and unload |
| Anisotropic | [Sampler changes](../Anisotropic/src/addon.cpp), [diagnostics](../Anisotropic/src/sampler_stats.hpp) | `sampler_stats_test` for concurrent updates, overflow, snapshots and device replacement |
| FrameLimit | [Pacing and overlay](../FrameLimit/src/addon.cpp), [engine hooks and restoration](../FrameLimit/src/engine.cpp), [engine matching](../FrameLimit/src/game_code.hpp) | `frame_limit_test` with the game executable |
| StreamingFix | [Streaming controls](../StreamingFix/src/addon.cpp) | `streaming_fix_test` with the game executable |
| Shared settings or lifecycle | [Part](../common/part.hpp), [queue](../common/background.hpp), [registration](../common/addon.hpp) | Background queue, migration and lifecycle tests |
| Lighting | [Pass map](../RayTracing/docs/map.md), [appearance rules](../RayTracing/docs/look.md), [current status](../RayTracing/docs/state.md) | Offline lighting, then the affected scene |
| NPC Motion | [Source map](../NpcMotion/CLAUDE.md), [bone history](../NpcMotion/src/bone_history.hpp) | `bone_history_test` for pose reuse across game frames and generated presents, `fg_ui_alpha_test` for HDR UI |
| Vegetation and hair | [Source map](../VegetationAndHairFix/CLAUDE.md), [patch queue](../VegetationAndHairFix/src/patch_worker.hpp) | `patch_worker_test` for startup and retirement, `softedges_test` for GPU compositing |
| Game sessions | [Shared tools](../tools/README.md), [session rules](../CLAUDE.md#working-on-the-game) | Session tool tests and restoration hashes |
| Texture output | [Texture pipeline](../TextureUpscaler/README.md) | Format and rollback tests |
| Packaging | [Combined release procedure](one-addon.md), [install guide](../Combined/INSTALL.txt) | Validate both ZIP variants |

## Verification

| Goal | Command from repository root | Requirements |
|---|---|---|
| Static checks | `./lint.ps1` | PowerShell 7, Python, Ruff, Pyrefly, clang-format |
| Windows build and offline tests | `./tools/check_fast.ps1 -Build` | Build dependencies below. Check the output for skipped local suites |
| Portable native tests | `bash tools/tests/test_portable.sh` | Linux, C++20 and pthreads |
| Texture publication and switch recovery | `python -m unittest discover -s TextureUpscaler/tests` | Python, temporary files only |
| Baseline validation and replacement | `python RayTracing/tools/test_baseline_status.py` | Python and Git Bash, temporary files only |
| [GPU cases](#offline-lighting) | `bash RayTracing/tools/run_tests.sh --list` | Add `--synthetic` to list cases that need no captures |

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
native CPU, static DXIL and load tests on its own builds, keeps the selected binary's pre-test SHA-256 through packaging
and publishes only the named tag ZIP. The `-ReleaseTag` check compares the numeric tag
version with the CMake project and the staged add-on's file and product versions.
A prerelease suffix stays on the ZIP. Local `-Version` overrides remain available.

### Hair and frame generation checks

With the game closed and no other GPU tests running, use PowerShell at the repository root.
Run each command separately and check for exit code zero.

```powershell
./build.ps1 softedges_test fg_ui_alpha_test
./build/VegetationAndHairFix/softedges_test.exe
./build/NpcMotion/fg_ui_alpha_test.exe
```

The fast check with `-Build` also rebuilds the hair test without running it.
The hair test checks the composite against a CPU reference, checks the last pixel
of a partial group and delays a blend through resize and reverse submission.
Look for `passed` and check that the D3D12 debug layer
was available. The HDR UI test requires zero failures and zero D3D12 errors.
When a separate WARP device is available, the HDR test also checks that the pass refuses
its textures. In a live HDR session with frame generation and UI recomposition enabled,
look for `HDR 8-bit UIAlpha(69) tag accepted` in ReShade.log. `UIR=1` alone only confirms
that the runtime accepted the option. The clear and tag can come from different command lists.
See [recording lifetime](../VegetationAndHairFix/CLAUDE.md#recording-lifetime) for the live check.

### Failure injection and unload

With the game closed, run these checks from the repository root. The renderer fixture uses a
D3D12 device with ray tracing and the debug layer. The log test uses only its own process and files.

```powershell
./build.ps1 log_file_test
./build/StreamingFix/log_file_test.exe
./RayTracing/build.ps1 -Target frame_capture_test,manager_test
./RayTracing/build/frame_capture_test.exe --gbv
./RayTracing/build/manager_test.exe --upload-lifetime
```

- [Log discovery](../StreamingFix/tests/log_file_test.cpp) tests conflicting writers, stale markers,
  unavailable or malformed handle information, exceptions and restoration. It unloads a disposable DLL
  between fetching the write function and invoking it. In game, check the Streaming Fix startup line for
  Windows file caching. No fault injection runs in the game.
- [Queue recovery](../RayTracing/tests/submission_failures.cpp) builds a scene, holds the GPU behind a
  fence across the retirement window and drains a second queue first. It checks submission pairing,
  reset, close, signal and timing failures, delayed readback, allocator reuse and device generations.
- [Recorder recovery](../RayTracing/tests/recorder_failures.cpp) checks partial allocation, command
  recording, repeated signal failure, shutdown with a pending copy, mapping, writer backpressure and
  blocked output files. Each failure is followed by a successful capture on the same recorder.
- Both renderer fixtures run inside the required `frame_capture` case. The offline build simulates the
  device-removal sentinel without removing the actual device. The upload test separately checks
  water consumers and stale view generations without the legacy scene files.

### Renderer checks without the game

For alternate Steam libraries pass `-GameExe "D:/path/to/ff7rebirth_.exe"` to `tools/check_fast.ps1` or set `FF7REBIRTH_EXE`. An invalid explicit path fails preflight. A missing default executable produces a skip notice for FrameLimit, StreamingFix and the resolution menu.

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

[Combined/parts.csv](../Combined/parts.csv) lists standalone parts in registration order with INI paths, build profiles and DXC and DLSS packaging flags.
Both CMake entry points, packaging and CI use it. The `release` parts ship individually and in Combined.
Tagged release notes include the SHA-256 of the load-tested add-on. Compare it with the extracted
`.addon64` file using `Get-FileHash`.
The `lighting` parts join only the development variant of Combined and build standalone for testing.
When adding a part, update its registration, package allowlist and independent load expectations.
Run `python tools/check_contracts.py` to check these against the inventory.

## Session recovery

[ReplayJournal](../tools/session/replay.py) owns the durable transitions. The caller holds the
profile lock while staging a slot, requesting a launch or verifying restoration. Staging starts
without process IDs from earlier launches. A pending dispatch delays recovery without authorizing
a close. Only a successful launch records a new Steam request. A failed restore leaves the
original journal available for another attempt.

Discovery checks both local and OneDrive save roots. Paths to the same directory count once. Distinct populated profiles block staging and recovery, even for the same account.

Start, close and recovery share a Windows mutex keyed by the profile roots. A competing runner stops
before staging. The replay and RenderDoc wrappers hold the mutex throughout their session.
A checkout reserves the profile in `%LOCALAPPDATA%/FF7RebirthMods/sessions/<profile-id>.json` before
staging or launching. The record identifies its local `build/game_session.json`. Other checkouts
stop even after the owner's process exits. Use the indicated checkout for recovery. Keep its marker
and `build/saves_kept` together until restoration is verified. If a marker is missing, preserve the
backups and resolve that loss first. Older checkouts have no shared reservation, so finish pending
sessions there before switching. The updated runner adopts an older local marker on first locked use.

Graphics profile validation happens before dispatch. A pending `dispatching` timestamp delays recovery
but grants no permission to close a process. Only a successful Steam dispatch publishes a new request.
If Steam is still starting or a launch has just completed, recovery keeps the marker and backup.
Steam ownership requires the dispatched URL, a matching action and an explicit process report
near its creation time. The script waits for the final process after the launcher hands off.
Before input or close, both the PID and its exact creation time must match. RenderDoc uses
the live launcher and parent process chain instead. Restoring saves retires active ownership.
Let the launch resolve, then retry `python tools/game.py close --put-back` only if the session is yours
and nobody has played since. An unlogged request can keep recovery pending for 90 seconds.

For automatic selection, an exact match in a manual slot stays in place. The launcher checks the file digest and load row again before starting Steam. Only a temporary slot gets a removal record.

A staged test save is copied to a non-slot temporary name, verified and recorded with its file
identity before Windows publishes it without replacing an existing slot. Recovery removes an
interrupted copy only if its identity still matches the pending record.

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

Each target has an exclusive `.install.lock` during installation. A second installer stops
if any target is busy. Windows preserves the file displaced at replacement as a temporary
`.prior` file. If it differs from the backup, rollback restores that newer version.
If another writer changes the installed file during rollback, preserve both versions.
Inspect the paths in the warning, including any `.withdrawn` file, before retrying.

Before publishing the first file the installer flushes `FF7RebirthMods.addon64.install.json`
beside the add-on. A forced stop can leave a mixed pair. Keep the game closed. Retry with the
same build and target set, including `-WithDxc` if used originally. Omit `-Build` to avoid
relinking. The installer checks every target, backup and surviving temporary file before
resuming. It skips already installed files, completes the remaining replacements and verifies
the whole set before clearing the journal. A different build or changed file stops recovery.

For a conflict or missing original build, preserve the journal and files.
Compare each destination with `Hash` (selected) and `OriginalHash` (before installation)
using `Get-FileHash`. A null original means the file was absent. If all targets match the
selected hashes, the install finished. Otherwise restore only verified backups of replaced
files and set aside newly installed files whose hashes match. Preserve unexpected versions,
including any `Displaced` or withdrawn files, for manual review. After verifying the complete
set, move the journal to the backup directory before retrying.

## Offline lighting

With the game closed, build in `RayTracing` using `./build.ps1`. From that folder in Git Bash run
`bash tools/run_tests.sh --gbv && python tools/test_baseline.py diff`. Review differences
against the prior build before replacing any baseline. Use `--only name` for iteration.
For the direct lighting comparison use `--only ship.direct_hlsl` in the
[scene replays](../RayTracing/docs/lighting-tests.md#archived-regression-counterparts).
A pass establishes the assertions in those cases. Renderer startup, frame pacing, image quality
and exit still need live checks.

For a checkout without game data, build as above and run `bash tools/run_tests.sh --synthetic --gbv`.
Use `--synthetic --list` to see the 20 self-contained cases. They include generated mesh selection, mesh decoding with stale and corrupt inputs, and
subsurface lighting with known answers. This mode skips optional scene comparisons for lamps, sun maps
and motion blur. Logs go to `build/synthetic_output`, leaving the full baseline comparison intact.
The full gate also requires mist, both prop mask scenes, strands and draw pipeline inputs.

The suite acquires `build/gpu-suite.lock` before touching results. After a forced stop,
verify that no runner or test process remains before removing the empty lock directory.
Each full-run worker hashes its report when the test exits. The runner checks that hash
again before publishing the summary.

Every entry in the [case inventory](../RayTracing/tools/gpu_cases.txt) is required.
The full run records names in `build/test_output/executed.list`. A successful full run writes
one `case.<name> <executable SHA-256> <report SHA-256>` line per case in `run.txt`.
Comparison and repeat checks accept earlier baselines. Saving requires a fresh fingerprinted
run. Empty reports and changes to fingerprinted reports fail validation. These hashes identify
the executable and report only. Keep the adapter, driver and capture set with experiment notes.
To update a reviewed run, use `python tools/test_baseline.py save`. It checks required cases and
the exact output list, then verifies a staged copy before swapping directories. If interrupted with
only `<mode>.previous` present, rename it back to `<mode>` before comparing. If both exist, review
both before moving the previous copy aside. The regression tests run in temporary folders with
`python tools/test_baseline_status.py`.

Preserve these current fixture families when cleaning local capture storage.

| Repository-relative location | Tests or evidence |
|---|---|
| `captures/guided-rt` | Costa prop masks, cabin fur, pipeline classification and [scene replay](../RayTracing/docs/lighting-tests.md#replaying-the-december-23-captures) |
| `captures/sun-map` | Optional street and beach shadow projections, supplied together |
| `captures/gate-shine/mist` | Mist at the mine gate |
| `captures/motion_blur/game` | Optional comparison with original blur shaders |
| `RayTracing/captures` | Lamp inputs and remaining historical extraction data |

[Extraction scripts](../RayTracing/tools/rdc) and [test commands](../RayTracing/tools/run_tests.sh)
give the exact arguments. Recreate missing inputs from local recordings. Do not distribute game data.

### Baseline review on 2026-12-30

Both local modes were refreshed from successful 25-case runs on the RTX 5070 Ti. The previous
directories remain in `RayTracing/build/review-comparisons/{plain,gbv}-before-refresh` on the test PC.
The old plain run used historical draw and lamp captures. The current run checks Costa draw layouts
and skips missing optional lamp comparisons. GBV now includes the generated cut, mesh decode and
subsurface checks, both blur checks, 13 water reflection cases, 512 water update frames and 42,940
lighting profile checks. The changed sky and lamp samples also appear in the pre-change run of
`ee99d98`. Both that GBV comparison and a repeat plain run matched 23 of 25 normalized outputs.
The numeric samples in `direct_history_crowd` and `seen_player` varied despite passing assertions.
Inspect their diff, including the eye and face measurements, before accepting changes. No tolerance
or exclusion was added. Historical missing captures do not count as passes.
Run the [archived regression counterparts](../RayTracing/docs/lighting-tests.md#archived-regression-counterparts)
separately on a machine with the private exports. The replay report preserves the original baseline gaps.

### Compare repeated lighting runs

From `RayTracing/` in Git Bash, build once and keep the game closed. Use an empty directory for each experiment.
Run the suite twice with the same adapter, driver, fixtures, build and validation mode. Allow about six minutes on the development PC.

Full runs check each executable before and after execution against its first fingerprint
in the run. `repeat` rejects changed binaries and mixed legacy and fingerprinted inputs.
Two legacy runs can still be compared with a warning. Use `diff` for cross-build comparisons.

```bash
pair=$(mktemp -d build/repeats.XXXXXX) || exit 1
for run in a b; do
  bash tools/run_tests.sh --gbv || exit 1
  cp -R build/test_output "$pair/$run" || exit 1
done
python tools/test_baseline.py repeat "$pair/a" "$pair/b"
```

The report uses the same timing normalization as `diff`. It identifies the test, normalized line and decimal field (both one-based), minimum, maximum and spread. Exit 0 means identical normalized output, 1 means differences, and 2 means invalid inputs. Repeat reports leave the saved baseline alone. Retain the original logs to inspect units and material names. Never pool different builds to infer a tolerance.

The lamp test writes a synthetic 112-byte uniform block by byte offset to check the CPU decoder, spotlight direction, point-light falloff and sun rejection. The historical captures still supply the separate shader-identification and real-scene grid comparisons.

#### Crowded direct light on 2026-12-30

Two full GBV runs on the RTX 5070 Ti before the guide change differed in 119 decimal fields of
`direct_history_crowd`. The fourth eye sample was 1.16 and 1.24. A tile used to break ties by
hash slot, and colliding lamps could claim those slots in different thread orders. With one
slot per lamp for lists up to 64 and ties resolved by lamp ID, that report matched byte for
byte in two full GBV runs. Larger lists retain bounded hash insertion, so collisions can still
affect admission there. The synthetic crowded test repeats a 62-lamp sequence from fresh
history and compares raw output at frames 8, 9 and 16.

All four runs passed 25 cases and skipped 28 missing historical cases. In the revised pair,
23 normalized reports matched. `shot_lights` differed by 0.001 in two fields. `seen_player` varied
in 22 fields, including a hull control (3.99e+08 to 4e+08), the two-sided bounced-light control (575.670 to 577.996) and
blocked-light samples (spread up to 0.003). The pair measures variation on one machine.
These ranges are diagnostic observations and do not set acceptance thresholds.

#### Player and shot lighting

For a quick check after building `fit_seen_test`, run this in Git Bash from `RayTracing/` with the game closed.
It needs no local captures. Keep both reports on failure. The assertions in each test check the lighting
itself. The diffs also catch variations that stay within those assertions.

```bash
pair=$(mktemp -d build/lighting.XXXXXX) || exit 1
for run in a b; do
  bash tools/run_tests.sh --synthetic --only seen_player,shot_lights || exit 1
  mkdir "$pair/$run" || exit 1
  cp build/synthetic_output/{seen_player,shot_lights}.txt "$pair/$run/" || exit 1
done
diff -ru "$pair/a" "$pair/b"
```

Two full GPU-based validation runs on the RTX 5070 Ti on 2026-12-30 passed all 25 required cases and
matched on all 25 normalized reports. Both skipped 28 missing historical captures. Four reports still
differed from the older saved baseline (`cut_generated`, `direct_history_crowd`, `seen_player` and
`shot_lights`). The comparison below preserves those differences.

A cell's key seeds its rays. Its physical slot can depend on GPU scheduling. The static and moving caches
select complete hits after a dispatch barrier and read prior light during updates. Each path-traced player
fixture starts its own cache history. Moving cells ask for wider coverage on misses and on a sample of
hits. Only the selected hit can seed the cell with that wider estimate.

Static cells discard lower-ranked proposals as they arrive. Equal ranks still go to the resolver,
which breaks ties using all four words of the hit. Moving cells use the high bits of the same rank
for admission. The shared scratch space costs 23 MiB per renderer. Check `Bounce point proposals peak` in the sampled
health log. Above 524,288 proposals in a frame, the shader marks affected chains incomplete.
It also rejects chains longer than 1,024. The resolver counts each incomplete chain once and
never picks a winner from a partial set. Static cells expire for a fresh claim and moving cells
skip that lighting update. Scheduling can still affect which cells exhaust the pool or a hash bucket. Matching reports only establish
agreement at the printed precision for the runs compared.

Two Chapter 12 path-traced replays on the RTX 5070 Ti each logged 24 health windows on 2026-12-30.
Before filtering static contenders, two windows exceeded capacity (peak 1,118,255) and the resolver
truncated 20 chains. With filtering the peak was 327,663 and no chains were truncated. Those sampled
windows check buffer use. They do not establish image quality or a bound on every scene.

The filtered build passed all 25 required cases under GPU validation. Ranking static hits when offered
instead of at the next update changed the player and shot reports relative to `e79cab8`. Two plain
reruns of those cases matched the filtered build's GPU validation reports byte for byte.

#### Delayed submission comparison on 2026-12-30

On the RTX 5070 Ti, two plain runs and two GPU validation runs passed all 25 required cases.
The 25 normalized reports matched within each mode. The first validation run also matched
`5583224` across all 25 reports, before the remaining resource lifetime changes. The
second included the new delayed submission test in `frame_capture`. That test submits a copy
after newer work has exhausted both banks and checks descriptor retention and the copied bytes.
The 28 missing historical cases remain outside this comparison.

Only these reports changed from the older saved baselines. Both local references were refreshed
after preserving the earlier copies under `RayTracing/build/resize/before/`. No numeric
tolerances or normalization rules changed.

| Report | Reason for accepting the difference |
|---|---|
| `cut_generated` | Added flat and capacity fixtures raised coverage from 1 group and 6 meshes to 3 groups and 8 meshes. Zero mesh mismatches and zero validation errors. |
| `direct_history_crowd` | Stable lamp ordering changed the eye samples by up to 0.10. The fresh-history comparison and the checks against the reference both passed. |
| `seen_player` | Isolating scenes and resolving complete hits changed blocked-light and bounced-light controls. The path-traced hull's window and crack bounce ratios were both 1.000. The visibility and occlusion assertions passed. |
| `shot_lights` | The cache draw changed closed-room measurements by up to 0.01 nit. The cut, unchanged-lamp, distant-lamp and daylight checks passed. |

### Optional sun map comparisons

`sun_map` always runs its generated level. A full run also uses both `captures/sun-map/street`
and `captures/sun-map/beach` when present. A partial pair or empty export fails the run.
If both are absent, only the generated level runs. A baseline with captured projections
will still report their absence as a difference. To recreate the pair, run the
[static shadow exporter](../RayTracing/tools/rdc/rdc_static_shadow.py) in RenderDoc once per
scene with `RDC_FILE` set to the recording and `RDC_OUT` to the corresponding directory.
Check both scene names in the result of `bash tools/run_tests.sh --only sun_map --gbv`
from RayTracing.

### Recreate the five required scene cases

Run these from the repository root in Git Bash with the game closed. Preserve any existing
`captures/guided-rt` exports before regenerating. Use the original local RenderDoc files
`captures/ff7r_frame19959.rdc` (Costa promenade), `ff7r_frame22745.rdc` (shops) and
`ff7r_frame20426.rdc` (Chapter 12 cabin). Event IDs identify draws in those recordings only.

```sh
sh RayTracing/tools/rdc/export_cut_props.sh
sh RayTracing/tools/rdc/export_strands.sh
```

The first script exports both prop mask scenes and both pipeline inventories. The second exports
the cabin fur masks. For new recordings inspect the draw events first, then update the event lists
in the exporters and the test expectations together. See [the lighting test notes](../RayTracing/docs/lighting-tests.md).

For `mist`, use the Mythril Mine gate capture at frame 15016, dispatch 11598. With a new
capture select the fog integration dispatch by its bindings, since resource numbers can change.
Export the compute shader container and the 65,536-byte View constant buffer at b1.
Save mip zero of each 128 × 80 × 128 RGBA16F volume as raw tightly packed halves
(10,485,760 bytes each). Use the two SRVs and the post-dispatch UAVs.
The original intermediate dumps can recreate the fixture directly:

```sh
(
  set -e
  cd captures/gate-shine
  mkdir -p mist
  cp dispatch/eid_11598/shader_Compute.bin mist/shader.bin
  cp dispatch/eid_11598/cb_Compute_View.bin mist/view.bin
  cp fogpass/eid_11598/tex6572.bin mist/light.bin       # LightScatteringA, t0
  cp fogpass/eid_11598/tex6574.bin mist/takes.bin       # LightScatteringB, t1
  cp fogpass/eid_11598/tex6252.bin mist/sum_light.bin   # RWIntegratedScatteringVolumeA
  cp fogpass/eid_11598/tex6253.bin mist/sum_through.bin # RWIntegratedScatteringVolumeB
)
cd RayTracing
bash tools/run_tests.sh --only mist,prop_masks,prop_masks_f19959,strands,draw_pipelines --gbv
```

A filtered test run clears the full-run marker. Repeat the full suite before saving a baseline.

## Maintaining the project

Register new portable CPU tests in the shared inventory, GPU tests in the lighting inventory
and new tools in the relevant index. Keep current work in the handoff and put completed
experiments in dated records. The [December archive](handoff-20261229.md) preserves prior
builds, measurements and recovery instructions.
