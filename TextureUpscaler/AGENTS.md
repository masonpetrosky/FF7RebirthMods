# FF7RebirthTextureUpscaler

Python toolchain (`rebirthtex`) that AI-upscales FF7 Rebirth textures on the user's install and packs them into a `~mods` UE 4.26 IoStore container (`.utoc`/`.ucas`/`.pak`).

## Layout
- `rebirthtex/`: `iostore.py` / `iostore_writer.py` (UE 4.26 IoStore + Rebirth 4-byte header variant), `oodle.py` (pinned `oo2core_9_win64.dll`), `cityhash.py`, `zen.py` / `texture.py` (`FTexturePlatformData`), `dds.py`, `resize.py` (adds upscaled top mip, preserving original mips byte-for-byte), `upscale.py` (spandrel tiled GPU upscale + linear 2x downsample + low-frequency colour match), `pipeline.py`, `inventory.py`, `game.py`, `setup_deps.py`, `__main__.py`.
- `tests/`: CPU checks for formats, PresentMon, mip caching, publication and rollback.
- `tools/`: `audit_mod.py`, `batch_supervisor.py`, `verify_mod.py`, `make_test_mod.py`, `mod_switch.py`, `export_textures.py`, `texel_density.py`, `rd_texel.py`, `perf_capture.py`, `perf_compare.py`.
- `docs/`: `batch.md`, `perf-testing.md`, `exclude-pbrify-v4.txt`.

## Where it stands
- Published (Nexus 2440). No local copy of the pack is left: on 2026-12-14, at the user's request to free disk space, its backup outside the game and `work/cache` (the upscaled mips) were deleted, so the Nexus upload is the only copy and a new pack needs the full build again (many hours on the GPU). `work/inventory.csv` and `work/texel/need.csv` were kept. A need-based set for the blurry cliffs and moss (2048-4096 px textures below
  the game's median texel density, measured at the cliff in `../captures/ff7r_frame10633.rdc`, deleted 2026-12-14) is built but not run:
  `tools/texel_density.py` wrote `work/texel/need.csv` (1,009 textures, 2x or 4x), and `python -m rebirthtex build
  --list work/texel/need.csv ...` makes it (about 11 h, resumable from its cache; the GPU near its 16 GB, so the game
  closed; a container of some 30 GB against the previous 18.6). The user deferred the run on 2026-10-24 ("I don't
  want to spend 11 hours right now"): it runs only at their word.

## Verify & Invariants
- Unit tests from the module directory: `python -m unittest discover -s tests` (also run by `..\tools\check_fast.ps1` and CI).
- Lint & types: `..\lint.ps1 -Changed -PythonOnly` (`ruff` + `pyrefly`).
- Contracts: never commit game assets or git-ignored `.venv/`, `bin/`, `models/`, `work/`; keep original mips byte-for-byte intact in `resize.py` and re-parse rewritten packages.
