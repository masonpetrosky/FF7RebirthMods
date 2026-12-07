# Offline Ray Reconstruction Harness

Test what the player sees of our light through DLSS Ray Reconstruction without launching the game (`docs/archive/plan-stages-0-6.md`, "Ray Reconstruction offline").

## Pipeline
1. Generate RR-form frames with `probes_test --rr-frames <folder> <frames> --rr-upscaler <upscaler input> [--emissive <pre-lamp SceneColor>]` (via `tools/run_f9367.sh` or `tools/run_f8760.sh`, passing capture lamps as usual). Writes `<folder>/characters.bin` (1 byte/pixel: 1 on characters/props) and specular hit distance.
2. Run NPC Motion's RR binary: `../build/NpcMotion/rr_frames.exe` (`--frames-dir`, or `--color` for a single frame; `--save` for 4K outputs). Camera is static (zero motion vectors, capture jitter).
3. Compare outputs with `tools/rr_compare.py` (whole view, away from edges, 64 px tiles, box, metal contrast; `--png`).

## Capture Inputs
| Input | Capture 9367 (Hold deck) | Capture 8760 (Hold bar) |
|---|---|---|
| Upscaler input (TAA `InputSceneColor`) | `captures/upscaler_f9367/24748_2354.bin` | `captures/upscaler_f8760/36949_8848.bin` |
| Pre-lamp `SceneColor` (`--emissive`) | `captures/lampunits_f9367/target_21783_before.bin` | `captures/lampunits_f8760/target_30997_before.bin` |
| View / Depth / GBuffer A, B (`captures/composite_f*`) | `eid_24334`: depth `tex2268`, A `tex2293`, B `tex2298` | `eid_36165`: depth `tex3015`, A `tex3040`, B `tex3045` |
| GBuffer C (second dispatch) | `eid_24365`: `tex2295` | `eid_36196`: `tex3042` |
| Indoor `--sky` (`LastSky` from ini) | `991.9 588.5 501.5` | `1555.6 928.1 814.6` |

## Notes
- Always pass `--sky` indoors: without a sky to fit, the default seed (4100/4600/6400 nits) made the bar 1.76x too bright.
- `--rr-fake-motion <px:frames,...>` (e.g. `6:16,0:48`) binds synthetic own-motion vectors for testing glossy hold/fade (`GlossyMotionLog` format).
- Run-to-run bounce cache table fill order varies pixel luminance by ~0.0005; compare by metrics, not byte equality.
