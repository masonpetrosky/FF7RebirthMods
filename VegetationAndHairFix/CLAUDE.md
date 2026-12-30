# FF7RebirthVegetationAndHairFix

ReShade add-on removing foliage dithering (clean alpha-test DXIL patch) and blending hair/fur in layers (soft edges). Ships standalone or inside `Combined/`.

## Layout
- `src/`: `addon.cpp` (configuration, registration, overlay and device lifetime), `patches.cpp` (pipeline classification, clones and retirement), `patch_worker.hpp` (queue, first-present delay and device drain), `shader_cache.cpp` (settings generation, disk cache and patcher lifetime), `composition.cpp` (draw hooks, layer routing and the colour export). `runtime.hpp` declares the interfaces between them.
- Shader code in `dxil_patcher.cpp/.hpp` (DXIL patching + re-hashing via `common/dxc.hpp`), `soft_edges.cpp/.hpp` + `soft_edges.hlsl` (the hair's layers and the passes `Light`, `Downsample`, `Resolve` and, once glass and smoke are drawn, `Finish`, with both copies of the colour before written during `Resolve`).
- `../common/` holds `pipeline_recipe.cpp/.hpp` (PSO cloning, also used for water reflections) and `crc32.hpp`.
- `config/`: `FF7RebirthVegetationAndHairFix.ini` (`[VegetationAndHairFix]`).
- The negative shader cache uses `not_dithered.txt`. Older indexes mixed in failed patches, so the worker rechecks those entries on first use. Compiled shaders still use the same paths.
- `tools/`: `patch_worker_test.cpp` (CPU queue and teardown tests), `dxilpatch.cpp` (offline DXIL patcher CLI), `softedges_test.cpp` (D3D12 debug-layer test for `soft_edges.hlsl`: random frames against the passes worked out on the CPU; `--time`: what they take).
- Dev ini keys: `ReloadKey` (a virtual-key code: rereads the options in the game), `SoftEdgesView` (1-3, the debug views), `SoftEdgesJitter=0` (the kept light ignores the camera's jitter), `SoftEdgesTune` (spread, depth tolerance, normal power, the opacity that counts as solid, how much light is kept from the frames before: 0 = none), `SoftEdgesLater` (0: no `Finish`), `SoftEdgesShader` (a compiled `Resolve` to try).
- `docs/`: `layered-hair.md` (how the hair is judged and what it scored), `release-notes.md`, comparison PNGs.

The queue accepts at most 512 pending recipes and 16 MiB of estimated payload. Chapter 12 startup
measured 52 jobs and 1,660,287 bytes before limiting. Shared shader blobs count per queued reference,
excluding allocator overhead. Duplicates share one job. Pipeline destruction cancels pending work.
On overflow the current pipeline stays in use. Settings rebuilds retain one dirty flag per live source and retry on the worker after the queue drains. A first-time discovery that cannot fit still uses the game pipeline. Check the queue log for rejected jobs and peak usage.

## Recording lifetime

[Recordings](src/recordings.hpp) tracks direct command lists on each D3D12 device. A list
retains the native pipeline under the patch map lock and soft-edge resources under the
compositor lock. Close writes its own GPU marker after restoring game state. A present
polls these markers. The number of presents does not determine GPU completion.

The pool allows 512 pending recordings per device. Each blend reserves eight of the 128
shader-visible descriptor tables. If Finish runs on a different list both lists hold
the reservation. On exhaustion the affected override is skipped and the session check fails.
As elsewhere in the renderer the game submits each recorded list once. A closed list
that never runs can keep its slot until device teardown.

Use `tools/check_lighting_session.py` on the Chapter 12 flight log. Inspect
`GPU recordings` for a rising completion count, bounded pending count and zero skips.
The Chapter 12 PT run reached 25,371 completed recordings with a peak of 16 pending
and no skipped bindings or blends. This tests resource lifetime, not image quality.
The snapshot request stays active for 32 presents. Ray Reconstruction acquires the
snapshot under the producer lock and holds it until its own evaluation completes.

## Build, Test & Invariants
- Build: `..\build.ps1 FF7RebirthVegetationAndHairFix dxilpatch softedges_test patch_worker_test` (or `FF7RebirthMods` for Combined).
- From the module directory, run `..\tools\check_fast.ps1 -Build` (contracts, `load_trace`, and `check_shaders.py --all --shader-dir build\VegetationAndHairFix\shaders --fail-on-f64`); run `..\build\VegetationAndHairFix\softedges_test.exe` after editing `soft_edges.*`.
- Contracts: shaders compile with pinned `third_party/dxc/release` (SDK fallback); `..\package.ps1 VegetationAndHairFix` bundles `dxcompiler.dll`; check `..\docs\keys.md` before changing default hotkeys.
