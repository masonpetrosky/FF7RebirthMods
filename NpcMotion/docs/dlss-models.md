# DLSS model and HUD checks

Private Combined candidate, 2026-12-20. The model families use different letters. Our ray-traced
shadows and AO require Ray Reconstruction. SR tests here ran with both RR and the custom lighting off.

## Recommended setup (2026-12-26)

The [installation guide](../../Combined/INSTALL.txt) keeps the settings for playing separate from the
[DLSS 310.9.16 SDK](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16) pinned in `tools/fetch_dlss_sdk.ps1`.
At 4K on the test card, start at 50% input with RR Auto for lighting. Keep the game's SR hints for speed
when lighting is off or choose Auto for image quality. The slower SR model makes no difference while RR runs.
The [Streamline 2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16) test below covers an
optional HUD feature. Normal frame generation also worked on the shipped 2.8.

The overlay reports RR's loaded version and the hint used when creating the current view, including the
older-library fallback. A later menu selection only applies when the feature is recreated. An ambiguous
or missing version reads as unknown. The version check reuses the module scan at creation.

## Super Resolution

`SuperResolutionPreset=0`, the default since 2026-12-26, leaves the game its own hints: E, the model of DLSS 3. Until
then `-1` was, and it was nearly the whole cost of our mods without lighting. The flight of Chapter 12, 4K Performance on
an RTX 5070 Ti, one part at a time (`tools/compare_film.py record`, seconds 3 to 59, unfilmed):

| Loaded | GPU ms | fps |
| --- | ---: | ---: |
| Only the frame limiter, its limit off | 6.09 | 162.7 |
| NPC Motion, the game's own model | 6.08 | 161.4 |
| NPC Motion, K | 6.97 | 142.3 |
| NPC Motion, `-1` (M in this mode) | 7.57 | 131.1 |

With `SuperResolutionPreset=-1`, use the D3D12 device's adapter LUID to identify RTX 20/30 and
corresponding workstation cards. Ask for K there. Otherwise request NVIDIA's mode-specific default.
The 310.9.16 SDK selected K for DLAA, Quality and Balanced, M for Performance and L for Ultra
Performance in isolated tests. See [NVIDIA's guidance](https://www.nvidia.com/en-us/geforce/news/nvidia-app-dlss-4-5-dynamic-multi-frame-generation-available-now/).
Use `5` for deprecated E (CNN), or `10` through `13` for J through M.
The NVIDIA app can override the request. Restart after changing SR so the game's feature is created again.

The splash swap chain can present before NGX loads. Retrying only at frame 121 missed the main SR
creation. Retry early, then back off. In this build the hook was ready on frame 2. The game supplies
six explicit E hints. Writing only nonzero overrides would silently keep E on newer GPUs. Save and
change the six keys during SR creation only. Restore the old hints on return, using neutral zero for
a missing key. See `src/sr_hints.hpp` and `tests/rr_preset_test.cpp` for the scope and restoration tests.

With a 5070 Ti at 4K HDR, a diagnostic build saw six 5s at 1920×1080 → 3840×2160. The final two
tests saw six 11s (K) and six zeros (Auto), including the initial 1280×720 splash and the 4K creation
on frames 32–34. Two settled PresentMon display samples in each session gave 125.63 and 126.38 fps
for K, 117.12 and 118.22 for Auto. The hook sees a request. That comparison cannot identify the
model the driver selected. Different launches and scene changes also affect throughput.

## Ray Reconstruction

Auto requests F on 310.9+ and keeps the [old-library guard](ray-reconstruction.md) for the original
game. Check the loaded runtime and rerun `rr_test` for Auto, D, E and F before packaging. Do not
transfer the SR performance rule to RR. The cost relationship changes with the render size.

On 2026-12-26 all four `rr_test` runs on runtime 310.9.16 completed 613 RR frames with zero D3D12 validation
errors. NGX's own log listed F on Auto and D, E and F for their explicit requests, across all six quality
modes in each of seven creations. Separately, the ten Chapter 12 flights with lighting on in
`captures/compare/inn_72f7b0f` all requested F on Auto. The flight logs tell us what was requested.
The preset confirmations came from the offline test.

## Frame Generation

Keep the request for [UI recomposition](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md#66-enabling-user-interface-recomposition)
on by default. Check for Streamline interposer and DLSS-G plugin 2.11+ and DLSS-G runtime 310.5+.
Recheck missing versions on Present. Preserve unsupported or future option structures and retry the
game's original options if the modified request fails. With HDR, supply separate 8-bit opacity only
after acceptance. Toggle FG off and on after changing the option. The driver controls preset B.

Six local sessions used the same 4K HDR setup, with the original game files and settings restored at
the end. In the four FG sessions, RR used F at 50% input. PresentMon display FPS includes generated
frames. The stock Streamline 2.8 game still generated frames but could not request the new UI option.
An isolated test used a complete matching set of 2.14.16 libraries and DLSS-G 310.9.16.

| Streamline | UI request | FG 2× sample 1 | Sample 2 |
| --- | --- | ---: | ---: |
| 2.8 | unavailable | 119.76 | 122.44 |
| 2.14.16 | off | 120.90 | 120.04 |
| 2.14.16 | accepted | 118.27 | 118.41 |
| 2.14.16 | accepted, repeat build | 118.78 | 119.32 |

The runtime accepted options v3 → v4, the HUD-free scene and 3840×2160 R8 UIAlpha. Four 195-frame
crops of the Commands Menu during movement showed no whole-pixel shifts with the request off or on.
Desktop capture ran at 60–66 Hz and missed some displayed frames. This verifies the request and the
observed HUD stability. It cannot establish preset B selection or a visible improvement on every
generated frame. No Streamline replacement is installed or included in the package.

### Command list lifetime and HDR opacity (2026-12-26)

With stock Streamline 2.8, the ship menu ran at 2× and 4× with path tracing. The log showed the expected
two and four displayed frames per rendered frame and `UIR=0`. The native UI pass requires a compatible
Streamline, so this session checked the fallback.

`fg_ui_alpha_test` runs the same lookup and D3D12 opacity pass directly on synthetic textures. All 47,037,654
opacity values matched, including the fifth frame through a four-texture ring, a resize from 3840×2160 to
1283×723, both byte orders and inverted alpha. A removed list and a replacement at the same addresses each
skipped extraction until a new bind. The D3D12 debug layer reported no errors. The test checks the callback
that requests state restoration. It cannot check Streamline's acceptance or the game's subsequent draws.
