# Rebirth lighting status

## Combined 0.2.0 candidate · 2026-12-20

The initial local test used 64463e3 on Steam build 23447986 with ReShade 6.9.1 full (API 21),
NVIDIA DLSS 310.9.16 and the dedicated RenoDX add-on. See [installation](../../Combined/INSTALL.txt)
and [settings](settings.md). This build remains private. The old Nexus 2627 archive is a separate
developer experiment. The 0.1.0 draft and the standalone releases are unchanged. The previous
[lighting snapshot](archive/state-20261216.md) records the path tracer and its open problems.

### What runs

All six parts load. NPC Motion starts Ray Reconstruction (RR) automatically with the renderer.
F2 toggles the traced lighting during play. It keeps RR active, which matters for performance
comparisons. The game keeps its ambient lighting, reflections, skin and water. The replacement
passes cover the sun, local lights already shadowed by the game, and ambient occlusion (AO).
The release profile requires RR, keeps fallback passes and never turns on GI, additional light
sources, extra local shadows, reflections or path tracing from old feature settings alone.
Leave `ExperimentalLighting=0`. The HUD and log distinguish game lighting from traced lighting.

ReShade API 21 builds the top-level acceleration structure through the recording command
list. Native geometry capture and bottom-level work are still D3D12. Keep the callback on each
list across resets. The offline D3D12 harness exercises the native fallback.
RR validates the fixed subrect, linear HDR input, reversed depth, motion scale, view and
unjittered projection. It queries the denoiser's optimal dimensions and keeps the actual input
dimensions. Both were 1920×1080 at 3840×2160 Performance. Bad inputs leave the frame to the game.
The engine's Streamline files stay intact. The build uses the game's DLSS installation.

### Chapter 12 flight review

The [camera-cut tests](flight-020.md) found 23 missing transparency guides per flight when the
upscaler changed colour formats. The new hair pass preserves both formats before blending.
All 55,800 measured RR evaluations now have matching guides. The lighting checks covered
58,032 frames without skips. At 4K HDR on a 5070 Ti, 310.9.16 with RR averaged 80.3 FPS with
traced lighting and 103.4 FPS with game lighting. One 96 ms hitch remains unexplained.
Keep 0.2.0 private. After the comparison, the everyday profile moved to 7534bc9 with its original
settings and the four new model controls. See the [handoff](../../HANDOFF.md) for the startup check.

### Earlier picture and performance checks

- Kalm, Chapter 2 bedroom. At 500 cm and full strength, AO dropped median bookshelf luminance
  from 1.25 to 0.57 nits and door luminance from 1.69 to 0.81. The 150 cm, 0.80 preset gave
  1.03 and 1.35 nits and kept detail in the books. The lit foreground floor was about 25%
  brighter than the game in the same view. A 250 cm reach kept almost all that change while
  darkening the room again. The overlay can adjust reach, strength and samples.
- Costa del Sol, Chapter 12. At the shorter reach the bench and wall below the ledge still had
  more contact shading while the sunny pavement changed less than 1%. On the 5070 Ti, two AO
  rays per pixel cost another 1–2 FPS. The 24-frame fine temporal noise test showed no consistent
  improvement across eight regions beyond repeat variation. Keep one ray per pixel every frame.
- The final 4K HDR checks used game/UI white 203 nits, peak 1000, RenoDX grain zero, DLSS
  Performance and no generated frames. Two 10-second PresentMon runs each, on/off/off/on.
  Kalm averaged 75.6 and 76.8 FPS on, 87.6 and 87.9 off. Costa del Sol averaged 72.7 and
  73.2 on, 87.9 and 88.2 off. The Costa test kept local crash diagnostics and shortcuts.
  A separate control with the renderer and RR both off measured 118.8 and 119.6 FPS in Kalm.
  These are single-machine results. The two scenes, camera motion and menus do not cover an
  entire playthrough, all cutscenes, every streaming transition or lower-memory GPUs.
- The first personal-profile camera sweep contained a 99.6 ms present interval. Eight follow-up
  sweeps in opposite test orders, four each with lighting on and off, peaked at 24.1 ms. The
  personal profile averaged 67.2 and 66.0 FPS on, 78.4 and 77.8 off. The release INI measured
  70.3 and 70.5 on, 80.8 and 81.3 off. The cause of the single long frame remains unconfirmed.
  Keep the two configurations separate in comparisons.

### Reproduction

Use the top-level `tools/game.py` with a test save and `--plain`. For the older Kalm save
add `--load-row -1`. Check the view after loading. Close with `--put-back` and compare save
hashes. Keep temporary diagnostic bindings out of the installed INI. See [keys](../../docs/keys.md).
The local `captures/combined020` holds selected private logs and timings.

- Run `tools/check_fast.ps1 -Build` and `package.ps1 Combined`. The latter checks archive
  contents, DXC hash, hotkeys and the shipped defaults.
- Run `build/NpcMotion/rr_test.exe <Win64> <scratch>` with Auto and `--preset D`, `E` and `F`
  on 310.3.0 and 310.9.16. All eight runs produced 193 RR frames each, rejected nine bad
  input cases, recovered on the next valid frame and ended with zero D3D12 validation errors.
  Older runtimes can substitute a supported model. Run `build/VegetationAndHairFix/softedges_test.exe`
  with GPU validation to check both pre-blend images, stale or unsupported requests, resize and re-enable.
- Run `bash tools/run_tests.sh --gbv --only flat_table,pass_times,frame_capture,fit_seen`
  from RayTracing after building its tests. All four passed with GPU validation. The synthetic sun, local and AO
  cases in `fit_seen` run 42 dispatches over 36,864 pixels each. They include a moving edge,
  re-exposure, AO at 30, 90 and 180 cm with a 150 cm radius, and changing samples between
  frames. The other 32 tests failed for missing data from before
  the December cleanup. Recapture fixtures before treating that suite as a release check.
