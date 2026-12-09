# Repo-Wide Tools Index (`tools/`)

## Build, Verification & Deployment
- `tools/check_fast.ps1` — ~10 s CPU-only pre-flight (lint, contracts, `TextureUpscaler` tests, CPU C++ tests, `load_trace`, static DXIL checks).
- `tools/check_contracts.py` — Static invariants: include boundaries, INI/key registry, shipping shader hygiene, `common/links.hpp` `static_assert`s, DRED markers, and doc/map hygiene.
- `tools/install.ps1` — Game-closed install of `Combined` (`FF7RebirthMods.addon64`) with timestamped backup and `install-log.txt`.
- `tools/test_load_trace.py` — Automated load/unload/INI-migration/coexistence contract suite driven by `tools/load_trace.cpp` + `tools/load_trace_reshade.cpp`.
- `tools/fetch_dlss_sdk.ps1` / `tools/fetch_dxc.ps1` — Fetch git-ignored NVIDIA DLSS SDK headers and pinned DXC release into `third_party/`.

## In-Game Performance, Noise & Visual Sessions
- `tools/perf_session.py` / `tools/perf_report.py` — Interleaved PresentMon frame-time tests and summary tables.
- `tools/noise_session.py` — Temporal flicker/noise measurement with per-mod toggles.
- `tools/orbit_session.py` / `tools/orbit_faces.py` — Camera-orbit motion smear/lag capture and face-blotch analysis.
- `tools/framelimit_session.py` — Frame pacing / latency verification for `FrameLimit`.
- `tools/cpu_sampler.cpp` / `tools/cpu_profile.py` / `tools/cpu_symbols.py` — Sampling CPU profiler and PDB symbol breakdown for game + add-ons.
- `tools/gpu_timer.cpp` — Dev-only ReShade add-on timing Shader Injector passes on GPU.
- `tools/shot_bands.py` / `tools/decode_png16.ps1` — Still-view texture-detail comparison and 16-bit HDR PQ PNG decoding.

## RenderDoc Capture & Analysis
- `tools/launch_rdc.ps1` / `tools/psopatch.py` / `tools/rdc_trigger.py` / `tools/wait_capture.sh` — Launch game under RenderDoc 1.47 (disabling SCSKiller + driver PSO cache), trigger, and wait for `.rdc`.
- `tools/rdc.sh` — Run any RenderDoc Python script headless (`RDC_FILE=... RDC_OUT=... tools/rdc.sh <script>`).
- `tools/rdc_survey.py` / `tools/passes.py` — List draws/dispatches with bound resources and group them into passes.
- `tools/rdc_inspect.py`, `tools/rdc_events.py`, `tools/rdc_flow.py`, `tools/rdc_rootsig.py`, `tools/rdc_pixhist.py`, `tools/rdc_drawbox.py` — Inspect draw state, API calls, data flow, root signatures, pixel history, and screen bounds.
- `tools/rdc_bufdump.py`, `tools/rdc_texdump.py`, `tools/rdc_shaderdump.py`, `tools/rdc_thumb.py` — Extract raw buffers, textures, shader bytecode, and thumbnails.

## Game Executable & UE Asset Analysis
- `tools/disasm.py`, `tools/xref.py`, `tools/xref_addr.py`, `tools/callers.py`, `tools/cvar_refs.py`, `tools/memread.py` — Disassemble `ff7rebirth_.exe`, trace string/RVA xrefs and callers, locate CVars, and read live memory (read-only).
- `tools/ue_export/` (`Program.cs`), `tools/level_lights.py`, `tools/augment_lamps.py` — Export unversioned UE assets (using `gamedata/usmap`) and cross-check/augment off-screen level lights.
