# Where the project stands

Milestone snapshot (update when the installed build or next goal changes; per-build history lives in `git log`, and builds 43–71 are archived in `docs/archive/state-history.md`).

**Installed in the game:** Combined add-on `FF7RebirthMods.addon64` (`..\Combined\`), built 2026-12-08 from `620e1dc+` (matching `6941f9c`, with `PathTraced=1` in `FF7RebirthMods.ini` `[FF7RebirthRayTracing]`). Prior backup: `FF7RebirthMods.addon64.b69g.bak` in Win64 (future installs via `..\tools\install.ps1` log to `..\..\Backups\FF7Rebirth\install-log.txt`).

**Release target:** Combined add-on Nexus launch waits for ray tracing + path tracing ready (`..\docs\one-addon.md` step 5); Combined 0.1.0 GitHub release (`Load=0` for Ray Tracing) remains a draft.

## Current State (`6941f9c`, 2026-12-08)
- **Default lighting & UI (`9832187`, `8c55157`):** Path Tracing (`PathTraced=1`) is the default lighting engine, locked to High in release UI with a single master ON/OFF toggle (`ToggleKey=F2`) and compact top-left HUD (`ShowState`); `ShowDebugState=1` restores per-pass debug rows and quality preset cycling.
- **Direct light (`DirectLightPT`):** ReSTIR DI + soft sun disc with dense-room (>64-lamp) exact top-4 + RIS tail, unbiased visibility reuse, fast-moving/camera-turn stratified sun rays, and 30-nit character specular cap (`7bc4c58`, `e58f673`, `217de0c`–`fde9939`). Zero-copy pause-menu handling (`4fd8f0b`) and guarded `NoteFit` overrides (`4151faa`, `f4bdadc`).
- **Indirect light (`PathIndirect` + SHaRC):** 3-pass Software-SER pipeline (`kPathIndirectBase`, `kPathIndirectSpec`, `kPathIndirectChar`), unified physical lighting (`6941f9c`), direct-lit environment specular (`620e1dc`), full-irradiance SHaRC bounce cache (`kBounceMaxSamples = 32`), screen-to-world emissive GI, and 2nd-bounce metallic reflections (`16ef9f6`–`6941f9c`).
- **Water reflections (`e4c1e57`, `d991825`):** 3-pass RT water reflections on `TranslucentBasePass` (`WaterGbufPS`, `WaterReflectCS`, `WaterPatchPS`) with clean exit teardown.
- **Offline verification (`6941f9c`):** `build/rr_verify.exe` + `tools/verify_pt_offline.py` check metallic contrast, fireflies, 64 px temporal pulsing, and skin/metal smoothness across `8760`, `8760_move`, `9367`, `8775`, and `7739`.
- **Co-shipped `NpcMotion` updates:** Streamline DLSS-G Preset B (UI Recomposition + fullscreen menu detection) and state-safe HDR 8-bit `UIAlpha` extraction (`0842489`, `dacfde3`, `0d93a2d`).
- **Latest offline GPU benchmark (`620e1dc`, 1080p 8760 270-lamp bar):** `PathIndirect` `2.733 ms` + SHaRC `0.229 ms` = **`2.962 ms`** total (vs `8.25 ms` Hybrid RT); 31/31 GBV PASS, 0 `f64` / 0 B `alloca`.

## Next
- **Stage 7 item 5:** Confirm `6941f9c` in game across motion (orbit + sprint), indoors (bar/sundeck), and outdoors (Kalm sun), and cross-check against `verify_pt_offline.py` and the path-traced reference.
- **Stage 8:** Release prep (README, shipped ini defaults, Nexus page, publish Combined release — each public step waits on user OK).
