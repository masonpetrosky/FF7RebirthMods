# FF7RebirthNpcMotion

ReShade add-on fixing NPC motion vectors, DLSS parameters (pre-exposure, jitter phases, 58% Balanced step, mip bias), DLSS-G Preset B, and DLSS Ray Reconstruction. Ships standalone or inside `Combined/`.

## Layout
- `src/`: `addon.cpp` (lifecycle, present, links and overlay), `motion_runtime.hpp` (interfaces), `game_patches.cpp` (console variables, menu and bias changes, their controls and unload restoration), `skin_shaders.cpp` (reflection and pipeline lookup), `motion.cpp` (command lists, view reads and draw callbacks), `bone_history.hpp` (pose reuse and frame statistics), `ray_reconstruction.cpp/.hpp` (NGX and evaluation), `rr_camera.hpp` (history reuse), `../common/gpu_completion.hpp` and `../common/gpu_markers.hpp` (GPU retirement), `rr_guides.cpp/.hpp/.hlsl` (guide allocation, recording and retirement) + `rr_preset.hpp` (DLSS-RR, linked with `RayTracing` via `common/links.hpp`), `dlss_fg.cpp/.hpp` + `command_lists.hpp` + `fg_ui_alpha.hpp/.hlsl` (Streamline DLSS-G Preset B + HDR 8-bit `UIAlpha`), `library_version.hpp` (versions of the loaded NVIDIA libraries), `dlss_probe.cpp/.hpp`, `descriptor_mirror.cpp/.hpp` over `heap_views.hpp` (what each slot of the game's descriptor heaps shows), `resolution_menu.hpp`, `texture_bias_code.hpp`.
- `config/`: `FF7RebirthNpcMotion.ini` (`[NpcMotion]`; defaults F4/F5/F7/End).
- `docs/`: `recon.md` (main renderer/DLSS log), `ray-reconstruction.md` (RR design & inputs), `release-notes.md`.
- `tests/`: CPU (`bone_history_test.cpp`, `rr_camera_test.cpp`, `rr_completion_test.cpp`, `rr_preset_test.cpp`, `heap_views_test.cpp`, `bias_routine_test.cpp` + `.asm`, `resolution_menu_test.cpp`, `reflect_test.cpp`) and NGX GPU (`rr_test.cpp`, `rr_frames.cpp`, `rr_harness.hpp`).
- `tools/`: `dlss_preset_check.cpp` (which SR model a DLSS library runs per mode and hint), `nvidia_files_session.py` (one driven session on other NVIDIA files, put back after), `fg_hud.py` (the HUD in generated pictures against the game's own), `dlss_subrect_check.cpp`, `rdc_bonerange.py`, `rdc_postvs_motion.py`, `rdc_skinstate.py`, `skin_frames.py`, `velocity_view.py`.

## Build, Test & Invariants
- Prerequisite: `..\tools\fetch_dlss_sdk.ps1` (populates git-ignored `third_party/dlss/`).
- Build: `..\build.ps1 FF7RebirthNpcMotion bone_history_test rr_preset_test bias_routine_test heap_views_test` (or `FF7RebirthMods` for Combined).
- From the module directory, run `..\tools\check_fast.ps1 -Build` (runs `command_list_test`, `bone_history_test`, `rr_preset_test`, `bias_routine_test`, `heap_views_test`, contracts, `load_trace`, and `check_shaders.py --all --shader-dir build\NpcMotion\shaders --fail-on-f64`).
- HDR frame generation, with the game closed and no other GPU tests running, from the repository root
  run `.\build.ps1 fg_ui_alpha_test` and `.\build\NpcMotion\fg_ui_alpha_test.exe`. This exercises the opacity pass
  even with the game's original Streamline 2.8. See [DLSS models](docs/dlss-models.md).
- Contracts: share cross-mod entry points only via `common/links.hpp` with `static_assert` signature checks; check `..\docs\keys.md` before changing default hotkeys; keep all 3 shaders (`kRrGuides`, `kRrShowGuide`, `kFgExtractUIAlpha`) free of `f64`.
