# Performance testing

Higher-resolution textures can cost performance in two ways: more VRAM (if the texture
streaming pool overflows, the engine drops mips and textures get blurrier) and streaming
hitches when bigger mips load. The tools below compare frame times and VRAM with the mod on
and off.

## Interrupted switches

Keep the game closed and rerun `python tools/mod_switch.py on` or `off` from TextureUpscaler with
the same pack name. Either direction works. Concurrent retries on this pack are blocked until the active switch exits. The hidden `.switch.json` receipt in `~mods_disabled`
records each original file's identity, size and modification time before the first rename. A retry
requires exactly one matching copy of each file across the two directories. A changed file or a
collision stops recovery. Preserve both directories and inspect the receipt before resolving it.
Enabling moves the TOC last. Disabling hides it first.

Publication into either managed folder checks for the receipt under the pack lock.
Finish the switch before rebuilding there. Use a separate output directory for normal builds.

## Interrupted publication

With the game closed, repeat the build with the same output directory and pack name.
Before writing a new container, the writer checks the file identities in
`.<pack>.rollback/publication.json` under the pack lock. It keeps a complete new set
or restores the previous set with the TOC last. Switching waits for recovery.
If the receipt is missing or invalid, or another writer changed a member, preserve
the live files and rollback directory for inspection. An abandoned `.iostore-*` staging
directory can still occupy disk space. Check its contents after recovery and make
sure no other build is using it before removing it.

## Tools

Setup and capture verify the SHA-256 of PresentMon 2.6.1 x64. They look in
`%USERPROFILE%\Documents\Tools\PresentMon\2.6.1` first. On a standalone checkout
run `python -m rebirthtex setup` from `TextureUpscaler` to download the same
version into `bin`. An old unversioned `bin\PresentMon.exe` is ignored.

| Script | Purpose |
| --- | --- |
| `tools/perf_capture.py <label> [seconds]` | Records PresentMon frame times plus nvidia-smi VRAM/utilization once per second. Needs a UAC approval for PresentMon. |
| `tools/perf_compare.py <label> [<label> ...]` | Per-run and averaged stats (avg FPS, 1%/0.1% lows, p99/p99.9 frame time, hitches/min, GPU busy, VRAM) with % change vs the first label. |
| `tools/mod_switch.py on\|off\|status` | Moves the mod between `Paks\~mods` and `Paks\~mods_disabled` (game closed). |

## Protocol

1. Nothing else using the GPU: pause any running upscale batch (it resumes from its cache).
2. Same settings for every run: same DLSS mode and frame generation state, no frame-rate cap
   (a cap hides differences; if one is unavoidable, compare **GPU busy ms** instead of FPS).
3. Two scenarios from the same save:
   - **static**: stand still with a detailed view for 60 s (steady-state GPU cost);
   - **traverse**: run a fixed route through an area with upscaled textures for 90 s (streaming).
4. Alternate configurations to cancel out thermal drift and shader-cache warm-up, restarting the
   game when switching (mods load at startup), for example:
   `baseline`, `upscaled`, `baseline`, `upscaled` (at least two runs each).
   Label runs per scenario, e.g. `static_baseline`, `static_upscaled`, `traverse_baseline`, ...
5. Compare: `python tools/perf_compare.py traverse_baseline traverse_upscaled`.

Differences smaller than the run-to-run spread (the ± values) are noise.
