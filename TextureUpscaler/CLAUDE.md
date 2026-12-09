# FF7RebirthTextureUpscaler

Python toolchain (`rebirthtex`) that AI-upscales FF7 Rebirth textures on the user's install and packs them into a `~mods` UE 4.26 IoStore container (`.utoc`/`.ucas`/`.pak`).

## Layout
- `rebirthtex/`: `iostore.py` / `iostore_writer.py` (UE 4.26 IoStore + Rebirth 4-byte header variant), `oodle.py` (pinned `oo2core_9_win64.dll`), `cityhash.py`, `zen.py` / `texture.py` (`FTexturePlatformData`), `dds.py`, `resize.py` (adds upscaled top mip, preserving original mips byte-for-byte), `upscale.py` (spandrel tiled GPU upscale + linear 2x downsample + low-frequency colour match), `pipeline.py`, `inventory.py`, `game.py`, `setup_deps.py`, `__main__.py`.
- `tests/`: `test_formats.py` (7 CPU round-trip tests for `cityhash64`, DDS, and IoStore).
- `tools/`: `audit_mod.py`, `batch_supervisor.py`, `verify_mod.py`, `make_test_mod.py`, `mod_switch.py`, `export_textures.py`, `texel_density.py`, `rd_texel.py`, `perf_capture.py`, `perf_compare.py`.
- `docs/`: `batch.md`, `perf-testing.md`, `exclude-pbrify-v4.txt`.

## Verify & Invariants
- Unit tests: `python -m unittest discover -s TextureUpscaler\tests` (also run by `..\tools\check_fast.ps1` and CI).
- Lint & types: `..\lint.ps1 -Changed -PythonOnly` (`ruff` + `pyrefly`).
- Contracts: never commit game assets or git-ignored `.venv/`, `bin/`, `models/`, `work/`; keep original mips byte-for-byte intact in `resize.py` and re-parse rewritten packages.
