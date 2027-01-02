# Investigating a rendering discrepancy

Choose a measurement that could rule out the proposed explanation. Keep
game assets, captures, extracted shaders, disassembly and tool output
under the ignored `captures/` or `private/` directories. Record the scene,
build, controls, results and remaining uncertainty in the test notes.

| Question | First measurement | Cross-check |
| --- | --- | --- |
| What did the game bind and sample? | RenderDoc event, pipeline, shader disassembly, SRV range, sampler and constants | Compare source bytes and samples at the same UVs across runs. An exposed mip range alone does not identify the sampled level. |
| What did the add-on submit? | PIX GPU capture of the add-on's work, event list and debug playback | Compare the order of builds and dispatches with Nsight Graphics. |
| How much work reached the GPU? | Nsight Graphics trace on a replay, with the counter names and measured interval | Check ray counts against the test, then use the unfilmed game route for player frame times. |
| Which triangle did a ray reject? | Log the inline query's candidates before commit, with IDs, distance, UV and keep decision | Check against the original material, at identical UVs. Count truncation and compare an unchanged control. |
| What feeds an engine parameter? | For unresolved CPU-side questions, follow the setting from registration to use in Ghidra | Confirm the resulting bindings in RenderDoc. A registration default alone does not establish the value used in game. |

## Game and add-on captures

[RenderDoc session and extraction tools](../../tools/README.md#renderdoc-capture--analysis)
include `rdc_place.py`, which sets the add-on aside for the game capture.
The [Corel rejected candidates](lighting-tests.md#corel-rejected-candidates-and-source-opacity)
were measured in a separate instrumented session. An unmodded capture
cannot show the add-on's acceleration structures.

With the game closed, run from the repository root in PowerShell 7.
Use a fresh output name. This example uses [the cut-out prop fixtures](../../docs/development.md#recreate-the-five-required-scene-cases).

```powershell
./RayTracing/build.ps1 -Target prop_masks_test -Log build/props.log
./RayTracing/tools/capture_dxr.ps1 -Name dxr-props -Frame 22745
```

The script runs the scene once to check the UVs and rays. It launches
separate copies under PIX and Nsight. The test presents to a hidden window
before mask collection and again after tracing through the cut-outs.
Inspect the resources and commands between presents. The back buffer is
unused. The capture mode omits the later stress tests and disables the
debug layer. Run the normal `prop_masks` and `prop_masks_f19959` cases
with `--gbv` for validation.

Under `captures/<Name>/`, open `props.wpix` and `props.ngfx-capture`.
The script compares `pix.csv` and `functions.json` for the order of
acceleration-structure builds, compute dispatches and presents. Matching
these names does not verify their arguments or pixels. On Costa frame
22745 both tools recorded five builds and 33 dispatches. The checks in
`rays.log` stopped all 19,311 rays through kept points and passed 2994
of 3014 rays through holes. This scene exercises props, separate from
Corel's environment meshlets.

Tested with [PIX 2612.15](https://devblogs.microsoft.com/pix/download/)
and [Nsight Graphics 2026.4.1](https://developer.nvidia.com/nsight-graphics/get-started).
Use `-PixDir` and `-NsightDir` for other installation paths. PIX playback
requires Windows Developer Mode on the test PC. The Nsight launcher option
`--no-block-on-interfering-application` prevents a prompt that can close
unrelated launchers on unattended runs.

## GPU counters

For a local capture made above, run the NVIDIA CLI with access to GPU
performance counters. The profiling session on the test PC used a single
elevated run of the NVIDIA executable. Driver permissions stayed unchanged.

```powershell
$ngfx = "$env:ProgramFiles\NVIDIA Corporation\Nsight Graphics 2026.4.1\host\windows-desktop-nomad-x64\ngfx.exe"
$dir = (Resolve-Path captures/dxr-props).Path
$out = (New-Item -ItemType Directory "$dir/trace").FullName
& $ngfx --activity 'GPU Trace Profiler' --replay "$dir/props.ngfx-capture" `
    --replay-warmup-passes 2 --start-on-replay-begin --stop-on-replay-end `
    --set-gpu-clocks unaltered --trace-timeout 40 --auto-export --output-dir $out --args '--present-hidden'
```

Inspect the `.ngfx-gputrace` file and tab-separated `GPUTRACE_FRAME.xls`.
On the RTX 5070 Ti, `rtcore__rays_cast_api_realtime.sum` reported 22,324
against 22,325 inputs. The difference of one is unresolved. Keep the
harness counts for correctness. The broader `rtcore__rays.sum` was 52,079.
Neither counter alone measures traversal time.

## Engine-side example

For the game executable with SHA-256 prefix `752807180c4ed919`,
`tools/inspection/cvar_refs.py` locates the registration of
`r.MassiveEnvironment.ShadowTextureLODBias`. In a private Ghidra 12.2
project, the function at RVA `690f60` registers storage at RVA `914ed1c`.
Functions at `d090c8` and `47f0d18` read it while preparing parameters.
The [captured shadow shader](lighting-tests.md#chapter-13-renderdoc-captures)
passes literal zero to SampleBias. These observations do not establish
how the engine setting affects SRV selection or residency. Check the
bound view and texture bytes before attributing a mip change to it.
