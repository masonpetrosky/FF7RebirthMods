# FF7RebirthVegetationAndHairFix

ReShade add-on removing foliage dithering (clean alpha-test DXIL patch) and adding soft-edged hair/fur blending. Ships standalone or inside `Combined/`.

## Layout
- `src/`: `addon.cpp` (ReShade hooks, pipeline classification, background patch worker, disk cache, overlay), `dxil_patcher.cpp/.hpp` (DXIL patching + re-hashing via `common/dxc.hpp`), `soft_edges.cpp/.hpp` + `soft_edges.hlsl` (soft-edge hair/fur passes `CoreColors`, `Downsample` and `Composite`, with both pre-fringe copies written during the blend).
- `../common/` holds `pipeline_recipe.cpp/.hpp` (PSO cloning, also used for water reflections) and `crc32.hpp`.
- `config/`: `FF7RebirthVegetationAndHairFix.ini` (`[VegetationAndHairFix]`).
- `tools/`: `dxilpatch.cpp` (offline DXIL patcher CLI), `softedges_test.cpp` (D3D12 debug-layer test for `soft_edges.hlsl`: random frames against the blend worked out on the CPU; `--time`: what the passes take. 0.05 ms at 1080p, most of it the targets' clears and transitions: working by 8x8 tiles that skip what has no hair saved 0.009 ms and was dropped, 2026-12-26).
- `docs/`: `release-notes.md`, comparison PNGs.

## Build, Test & Invariants
- Build: `..\build.ps1 FF7RebirthVegetationAndHairFix dxilpatch softedges_test` (or `FF7RebirthMods` for Combined).
- Verify: `..\tools\check_fast.ps1` (contracts, `load_trace`, and `check_shaders.py --all --shader-dir build\VegetationAndHairFix\shaders --fail-on-f64`); run `build\VegetationAndHairFix\softedges_test.exe` after editing `soft_edges.*`.
- Contracts: shaders compile with pinned `third_party/dxc/release` (SDK fallback); `..\package.ps1 VegetationAndHairFix` bundles `dxcompiler.dll`; check `..\docs\keys.md` before changing default hotkeys.
