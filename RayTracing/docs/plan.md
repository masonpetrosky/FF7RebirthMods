# Ray Tracing Plan (Stages 7–8)

Completed Stages 0–6 (builds 1–64) are archived in [archive/plan-stages-0-6.md](archive/plan-stages-0-6.md).

**Stage 7: path-traced mode** (ReSTIR direct and indirect light), denoised by RR.

*Stage 7's plan (2026-12-07).* Today's light is a hybrid: the game's light draws give the sun's and the lamps' direct
light (its BRDF, our visibility: the sun's disc, Tier 2), our rays the rest (the RR form's ambient light with the
bake's floor, the reflections, the AO). The path-traced mode makes every light ours, a pixel's light one estimate a
frame for Ray Reconstruction (as NVIDIA's path-traced games feed it), switched against today's form:
1. Build 66: the direct light ours, offline. The game's light shaders (9367's DXIL: 5101 the lamps, 165072 the lamps
   with a light texture, 165067 the sun) transcribed into `src/direct_light.hlsli`, every shading model they have,
   evaluated at the pixels; checked against the game's own light draws.
2. The lamps by ReSTIR DI: a pixel's lamp picked from its grid cell by its unshadowed light (RIS), reused from its
   last frame and its neighbours, one or two shadow rays a pixel a frame: every kept lamp (227 at the bar, 512 at
   most) at a fixed cost, the 25 cm sources' soft shadows as a path tracer has them.
3. In game: `PathTraced` (a test key): the game's lit light draws skipped and ours written in their place; today's
   form beside it by the key; the frame time judged whole.
4. One path a pixel for the rest: the pixel's BRDF sampled (diffuse and specular as one), hits lit by 2's lamps and
   the sun, the glow at hits (build 37's sections), the bounce cache ending paths, ReSTIR GI; the bake's floor kept
   (the user's level, 2026-11-28). In place of the RR form's PixelLight and the reflections' rays while on.
5. Judged against the path-traced reference (the tests' Paths with the same lights) for shape, the bake for level;
   then stage 8.
The light draws (9367, `captures/lights_f9367`): between the first lamp (21783) and the sun (23925) 127 draws light
the scene colour (124 of shader 5101, 3 of 165072), every one with the white 1 x 1 attenuation; after the sun 5
lamps with shadow maps (5101, 23996-24276), and nothing else writes it (`tools/rdc_writers.py`). The rest are each
lamp's shadow projection (5119, 165038) and its injection into the translucency volume (165022, twice a lamp). Of
`LightContextBitField` the shaders read only bit 0x20000, the attenuation (docs/recon.md, "The game's light shaders").
*Build 66 (brief, 2026-12-07): the direct light ours, offline.* `src/direct_light.hlsli`: a light's radiance toward
the camera at a pixel, unshadowed, as the game's light shader computes it from the G-buffer and the light's uniforms
(its falloff, spot, source size, every shading model's BRDF and the context bits), and the sun's. First the same in
numpy (`tools/direct_light.py`, from `tools/lamp_units.py`) to settle the transcription against the game's pixels;
then the HLSL in a `probes_test` pass with our visibility (the lamps' sources and the sun's disc sampled).
Checks: (1) 9367's lamps, unshadowed, numpy: on the pixels every lamp reaches unblocked in our scene, the game's light
(the scene colour before the sun minus before the first lamp, over pre-exposure) over ours within 1% at the median
pixel and 3% at the 25th and 75th percentiles, default lit with its metals and glossy surfaces; each other shading
model within 5% at the median or named with why. (2) The same on the bar (8760; its scene colour before the sun
dumped). (3) The HLSL against the numpy: within 0.1% at the 99th percentile pixel. (4) With our visibility averaged
over 256 frames against the game's shadowed light: per 64 px tile within 5% at the median; the tiles past it are
shadows the game's maps and ours draw differently, shown. (5) The sun on Kalm (8775; its scene colour around the
sun's draw and its light attenuation dumped): where the game's attenuation is 1 and our disc fully lit, within 1% at
the median pixel. (6) GBV clean, every other test as its baseline.

*Build 66 (2026-12-07): passes all six.* `src/direct_light.hlsli` (with `src/game_surface.hlsli`: the shading models'
ids, F0 and the DFG fit, which the reference's paths share) gives the game's light shaders' light at a pixel, every
shading model they light, the light texture and the sun; `tools/direct_light.py` is the same in numpy. The HLSL runs in
`local_shadow_test --direct` rather than a probes_test pass (that test already holds 9367's shadowed lamps, their maps
and our LocalVisibility); `tools/run_tests.sh` runs it on 9367 and the numpy's check 3 after it (`direct_light_hlsl`).
(1) 9367's 127 lamps before the sun, every pixel (none is shadowed in the game: the 13 with the attenuation bit read
the white dummy): the game's over ours 0.9975, 0.9993, 1.0000 at the 25th, 50th and 75th percentiles (default lit,
110274 px), the HLSL the same. (2) The bar's 255 draws 0.9967, 0.9991, 1.0013; skin 0.9973 at the median. Kalm's 7
lamps 0.996, skin and hair 0.996. The eye and subsurface profile have under 50 lit pixels in all three captures: only
check 3 covers them. (3) The lamps 0.009% at the 99th percentile pixel, the sun 0.0003%. It took the GPU's own sRGB
decode of G-buffer C (up to 0.54% off the formula; the test measures it) and the constants at full precision from the
buffer dumps (docs/recon.md, "The game's light shaders"). (4) The 5 shadowed lamps through our rays (256 a pixel in one
frame, stopped 25 cm short of the source): the median of 151 tiles 0.9995; the 27 past 5% are the ceiling fixtures,
which the game's maps shadow and our shortened rays see past, and the edges of the people (`<prefix>_tiles.png`). Over
the view ours is 0.708 of the unshadowed light, the game's 0.689. Through the game's own shadow (its attenuation as
the shader reads it) 0.9996 at the median, skin and hair alike. (5) Kalm's sun where its attenuation is 1: 0.9996 at
the median, skin 0.9997, hair 0.9998, cloth 0.9999. (6) GBV clean; every other test as its baseline. Ours leaves out
the eye's contact shadow (the game's screen-space march), which our rays replace.

*Build 67 (brief, 2026-12-07): the lamps by ReSTIR DI, offline.* Every kept lamp's direct light at the pixels at a
fixed cost, one shadow ray a pixel a frame: the lamps from the ring (lamps.hlsli's records and grid), their light by
build 66's `GameLampRadiance`, their visibility by LocalVisibility's soft form (a random point of the source, stopped
25 cm short). In `local_shadow.hlsl` beside DirectLight, run by `local_shadow_test --direct` on 9367. A pixel's
reservoir holds a lamp's index, its weight and M. Three forms, each measured before the next (as ReSTIR GI's):
A. RIS: up to 8 candidates from the pixel's cell's live lamps (every one where the cell lists 8 or fewer, else 8 drawn
   uniformly), each weighted by its unshadowed light here (the luminance of GameLampRadiance), one kept and shaded
   through one ray, times the reservoir's weight.
B. And the last frame's reservoir at the pixel, the reuse pixel permuted by 0 or 1 a side each frame and taken only on
   the same surface; its lamp through a table of each lamp's index the update before (the kept list re-sorts by
   distance at every update); M capped at 20 (RTXDI's default for direct light); both normalized by the generalized
   balance heuristic (each sample's target at both surfaces times their M, as build 22's pi / piSum).
C. And one or two spatial neighbours after it, the result the next frame's history.
And measured on whichever leads: the last frame's shadow ray reused (a sample found blocked dropped from the history,
RTXDI's visibility reuse: less noise in shadow, some bias).
The reference: every lamp's GameLampRadiance times the share of 64 rays to its source that reach it (DirectLight lamp
by lamp, the lamps rebuilt from the ring's records). The records carry no light texture: 9367's 3 textured lamps go
untinted in both, and the tint's share of the lamps' light is reported.
Checks (before any data): (1) Unbiased: the mean of 256 frames against the reference per 64 px tile within 2% at the
median and 5% at the 10th and 90th percentiles, over the view within 1%. (2) Each frame's noise (a pixel's deviation
over 32 frames over its light, floored at a tenth of its tile's, ReSTIR GI's measure) at most twice that of every lamp
with a ray of its own (Tier 2's form for every lamp: one ray a lamp against our one a pixel), at the median and the
90th percentile. (3) Independent samples for RR: the next frame's correlation and the right and below neighbours' at
most 0.1 (session 53: ReSTIR GI's 0.22 flickered under RR). (4) A fixed cost: the passes at most 1.0 ms at 1920 x
1080 on 9367's 130 lamps, and with the crowd (9367's lamps four times over, twice as large: up to 122 live lamps in a
cell) at most 20% more. (5) The lamps' order shuffled every frame, through the table: (1) and (2) within their bounds.
(6) GBV clean, every other test as its baseline. The default is the form that passes with the least noise; the
camera's motion (the game's motion vectors, the last frame's depth) and the add-on's pass are item 3's.

*Build 67 (2026-12-07, offline): PASSED.* Form B (RIS 8 + temporal reuse with 2x2 permutation, M cap 20, generalized
balance heuristic, no spatial or visibility reuse) wins (`DiInitial` and `DiShade` in `src/local_shadow.hlsl`, shared
grid lookup in `src/lamp_grid.hlsli`). On 9367's 132 lamps (grid 27x11x11, 388 cm, up to 18 live lamps a cell; the 3
textured lamps' tint is 0.850% of the unshadowed light): (1) 256-frame tiles at 10/50/90% against the 64-ray reference:
form A 0.9976 / 1.0000 / 1.0039 (view 1.0026), form B 0.9941 / 0.9999 / 1.0082 (view 1.0021), form C1 0.9887 / 1.0004 /
1.0176 (view 1.0010), form C2 0.9800 / 0.9994 / 1.0127 (view 0.9966); visibility reuse biased the 10th-percentile tile
dark (B+vis 0.7738, view 0.9766; C1+vis 0.5106, C2+vis 0.4174). (2) 32-frame noise at 50/90% and mean: form B cuts
90th-percentile noise more than in half against form A (0.0825 / 0.4592 / 0.2334 against 0.0000 / 1.0729 / 0.2334);
spatial reuse raised noise (C1 0.2566 / 0.7529 / 0.4066, C2 0.2765 / 0.7976 / 0.4260); 1 ray/lamp has 0.0000 / 0.0000
at 50/90% because >90% of lit pixels sit outside soft penumbras (mean 0.1062; B+vis 0.0809 / 0.2770 / 0.1390). (3) Form
B correlation right -0.076, below -0.076, next 0.089 (all <= 0.1; A -0.000 / -0.000 / -0.032). (4) Timing at 1920x1080
(median of 16): form B 0.424 ms (init 0.206 + shade 0.218) on 132 lamps and 0.972 ms (0.650 + 0.322) on the 528-lamp
2x-radius crowd (up to 176 live lamps a cell), both under 1.0 ms (2.29x because 9367's cells average <3 lamps while the
crowd saturates all 8 candidates and lights more of the view; A 0.357 / 0.858 ms, C1 0.554 / 1.189 ms, C2 0.643 / 1.316
ms). (5) Shuffled every frame through `LampRemap`: tiles 0.9924 / 0.9998 / 1.0091 (view 1.0000), noise 0.0825 / 0.4594 /
0.2334, corr -0.076 / -0.075 / 0.089. (6) Full suite GBV clean (29 of 29 passed), every other test at its baseline.

*Build 68 (2026-12-07, session 105, `025850d`): Stage 7 item 3 PASSED in game.* Fused single-pass `DirectLightPT` + `DirectLightFinish` (`src/direct_light.hlsl`, `direct_light.hpp/.cpp`, 0 B `alloca`, 0 `f64`) wired behind `PathTraced` / `PathTracedKey=231` / `path_traced=0|1`. Skips the game's local lights, local shadow projections, sun light, and sun projections under `ReplaceWhereFits` while keeping `NoteLamp`, `NoteSunLight`, and `AtAoReader`, then adds `(lamps + sun) * PreExposure` into `OutTextureColor` UAV at `AtComposite` using `KeptList::remap()`, `probes::LastLamps()`, `PrevView`, `PrevSurface`, and SSR's `GBufferVelocityTexture`. Offline on 9367: 256-frame tiles 0.9901 / 0.9998 / 1.0045 (view 0.9985), 32-frame noise 0.0805 / 0.4529, corr -0.075 / -0.074 / 0.097; 0.380 ms on 132 lamps and 0.860 ms on 528-lamp crowd (-11% vs 2-pass Build 67); GBV 31/31 clean. In game at The Hold's bar (session 105, 227 lamps, 4K HDR10, 2 interleaved rounds): total frame 22.01 vs 22.05 ms (our GPU 8.85 vs 9.22 ms: `direct light 0.700 ms` replacing `sun 0.155` + `local shadows 0.891`, -0.37 ms while shadowing all 227 lamps); `pt2/hybrid2` 64 px tiles 0.9557 / 0.9984 / 1.0244 (view 0.9846); PQ std median 0.00065 vs 0.00063, mean 0.00120–0.00156 vs 0.00163–0.00250, p99 0.0122–0.0218 vs 0.0263–0.0660; zero device removed. Build 68b reads all 8 G-buffer/AO/ThinFilm SRVs directly from `Composite`'s own bound descriptor table (same heap as `OutTextureColor`), eliminating the 1/228 descriptor-heap-wrap skip (727/727 passes, 0 skipped).

*Build 69 (2026-12-07, session 106, `e6c7a0e`): Stage 7 item 4 PASSED in game.* Unified 1-path-per-pixel BRDF-sampled indirect (`PathIndirect` in `src/probes.hlsl`, `probes::RecordPathIndirect`, `kProbePathIndirect` 54.8 KB / 6,566 IR ops / 0 B `alloca` / 0 `f64`), replacing `PixelLight`, `PixelLightExtra`, `ReflectRr`, and `ReflectRrChar` when `PathTraced=1` (toggle `path_indirect=0|1`). Probabilistically picks GGX VNDF specular ($p_s$) vs cosine diffuse ($1-p_s$), writes diffuse (+ bake floor fit on raw conditional `rad`) to `EnvironmentIrradianceB` and specular + `SpecularHitDistance` to `reflections::Buffer()` for `ReflectRrOut`. In game at The Hold's bar (session 106, 227 lamps, 4K HDR10, DLSS RR): total frame 19.00–19.15 ms (52.6 fps) vs 22.05 ms (45.4 fps) hybrid (-3.05 ms / +7.2 fps / +16%), our GPU 5.86 vs 9.22 ms (-3.36 ms: `PathIndirect` 2.85, `DirectLightPT` 0.70, `ReflectRrOut` 0.11; 1,240/1,240 passes, 0 skipped); `pt_full2/hybrid2` 64 px tiles 0.9824 / 1.0422 / 1.1403 (view 1.0161); PQ std med 0.00063, mean 0.00119, p99 0.01277 (lowest of all 5 steps). Build 69b (session 107) fixed two motion-only artifacts found in active sprint + camera orbit (`captures/session107_motion`): diffuse rays now use `emissive_cap = 0.0` (matching `PixelLight`) and 1 m cascade reach (`char_reach = 100.0`) on characters (`kind == 2`), and rough dielectrics (`roughness >= 0.70 && metallic < 0.10`) reuse the weight-`1.0` cosine ray (`p_s = 0.0`, glossy clamped to `[0.25, 0.90]`), eliminating orange emissive dots on NPCs and bright specular specks on Cloud's dark pants (`captures/session107_motion3` verified clean). Build 69c (session 107) added an unbiased 2-sample 16-candidate RIS fallback on freshly disoccluded pixels (`!got_prev`) and relaxed `by_motion` surface agreement (`dot >= 0.75`) in `DirectLightPT`, cleaning up disoccluded-face blotchiness behind moving foliage (`captures/session107_motion5`, 31/31 GBV PASS).

*Stage 7 item 5 (brief, 2026-12-09): the path-traced mode against the reference.* What the default shows had not been
compared with the tests' path tracer: build 69's tiles are against the hybrid form in game, `probes_rr`'s tile line is
the hybrid form's `PixelLight`, and `rr_verify` reports without a mark. `probes_test --pt-reference <frames>` does it:
`PathIndirect` as the add-on records it (quality 2, the bounce cache warm over 64 frames) with what the reference does
not hold switched off (the floor, the characters in a ray's first hop, the glow at hits, the sky's handoff to the
composite), each frame's output taken as Ray Reconstruction gets it (B where our mark is; the frame's specular sample
through the resolve's tests' form) and averaged over the frames, against `Paths` (the diffuse light) and `Specular`
(ours shown as the composite shows it: R times the game's factor) at the reference's pixels, per 64 px tile and by
class. On Kalm 8775 (the sun), The Hold's bar 8760 and the deck 9367 (their lamps, `--day-lamps`) and the market
7739 (a sunset capture under its day lamps: its level is no measure).
Checks (before any data): (1) The environment's diffuse light (no character, no metal): ours over the reference minus
1 within 0.03 at the median tile and 0.10 at the 10th and 90th percentiles, the darkest tenth's median 0.85-1.15, on
every scene. (2) The characters' and props' diffuse light (100 cm traced, the cascades past it): the median tile
within 0.10. (3) The specular light of the pixels with GGX rays of their own (roughness below 0.45 or metallic from
0.10), dielectric and metal apart: the median tile within 0.05, the 10th and 90th percentiles within 0.15. (4) The
rough dielectrics' specular light (roughness from 0.45: the diffuse ray reused), in bands 0.45-0.6, 0.6-0.8, 0.8-1:
against check 3's marks; a band outside them is fixed, or recorded with its share of the view's specular light.
(5) With the floor as installed, the environment's diffuse light over the bake per tile: the median 0.90-1.10 (the
level is the bake's, the user's ruling of 2026-11-28; the 10th and 90th percentiles reported). (6) Through Ray
Reconstruction (`tools/verify_pt_offline.py`, its frames from a committed script, the hybrid form the control on the
same frames): the whole view over the game's own 0.90-1.10 on every scene; fireflies above 5x none, or no more than
the control's; the 64 px tiles' pulsing and the characters' jitter at the 90th percentile no more than 1.25x the
control's. (7) In game (the installed build at the save's place, an orbit and a sprint, filmed): our passes in every
frame (no frame of the game's light in place of ours), a tile's light within 10% of the settled picture's 1 s after
the camera stops (`tools/tile_ratio.py`), the noise at rest and the long frames no worse than the play notes'
close-out (2026-12-09). (8) GBV clean, every other test as its baseline; the new check in the suite on Kalm.

*Stage 7 item 5 (result, 2026-12-09, session 110; install tag `s110-floor-pace-2`).* The check is
`tests/probes_pt_reference_test.cpp` (`pt_reference` in the suite, on Kalm; the lamp-lit scenes by hand at 192 frames,
`docs/rr-offline.md`), the verifier's frames come from `tools/rr_offline.sh`. Four things were wrong and are fixed.
**The glossy samples:** a frame's specular sample was the ray's light alone (a GGX ray's weight divided by itself, a
rough dielectric's cosine ray unweighted), the plain mean of the light where the lobe's weighted mean belongs: Kalm's
dielectrics with GGX rays of their own stood +0.070 / +0.266 / +0.584 over the reference (10th, 50th, 90th
percentile), the rough bands +0.31 to +0.52. The sample is now the ray's light times its weight over the weights'
mean (`src/ggx.hlsli`, `GgxMeanWeight`), and a rough dielectric's one ray comes from a mixture of the two lobes for
both lights (`RoughRay`). **What the camera sees through:** our scene holds things over a surface that the game's
picture does not show there (a culled second sheet of Kalm's paving, plants and litter not drawn at that distance);
the ground's rays started beneath them and all ended on them, a black band along Kalm's flower bed. Such a pixel's
rays now start over what the camera's own ray crosses (`SeenThroughOrigin`, asked only where a ray or the lift says
the surface is covered): the environment's pixels under a tenth of the reference's light 1.30% -> 0.58% in Kalm.
**The floor's fit** (found in the films of check 7): a cell's floor was the sum of its pixels' whole shortfall against
the bake over the sum of their openness, so the closed pixels' shortfall went to the open ones, up to 20x where a
cell was 5% open. A wall panel our scene still held a coarse mesh over (all its rays closed) built that up and
flashed when the finer mesh came: a clean patch of it 5.1 -> 21.2 nits within one filmed frame, 6.8 a second later
(the game's own lighting 9.0), in the build of the play notes too (0.7 -> 24). The fit is now the open pixels' own
shortfall (`FloorFitSample`: bounded by the bake, and one pixel's openness no longer moves another's light), the
gains 1.20 for the environment and 1.40 for the characters and props in both modes (`floor.hlsli`: at 1.0 the median
tile sat under the bake, the closed pixels having none). **The rebuilds' pacing** (the same films): the wall stood in
its coarse cut for 3.2 s after the look back, because a group was rebuilt at most every 300 frames, 2 groups at a
time, and every cut the game's streaming gave was taken, the coarser ones of what had just left the view too. Now
finer at once, coarser late (`Settings::coarsen_frames`, `CoarsenFrames=1800`): a cut that is only coarser is left
until it has stood 1800 frames in view or memory runs short, so what is looked at again still has its finer meshes
and needs no rebuild; a rebuild every 20 frames a group, 8 at a time (`manager_test`'s F).

Against the marks (Kalm at 64 frames, the bar and the deck at 192; each triple the 10th, 50th and 90th percentile of
a 64 px tile's ours over the reference minus 1). (1) The environment's diffuse light: Kalm -0.043 / -0.009 / +0.041,
the darkest tenth 1.018, at the marks; the bar -0.060 / +0.012 / +0.097 (1.039), at the marks; the deck -0.111 /
-0.013 / +0.110 (1.027), its tails 0.01 over (the reference's own two runs differ there at 192 frames); the market
-0.005 / +0.013 / +0.060 (1.054). Pixels under a tenth of the reference: 0.58%, 0.85%, 0.72%, 0.19%. (2) The
characters' and props' diffuse light at the median: +0.015, -0.038, -0.061, -0.009: at the mark. (3) Dielectrics with
GGX rays of their own: Kalm +0.003 / +0.039 / +0.143, at the marks; the bar +0.032 / +0.146 / +0.453 (75.5% of its
specular light), the deck +0.030 / +0.152 / +0.550 (68.5%), the market +0.013 / +0.084 / +0.410 (22.7%): over, by the
cascades' light at the rays' hits, which reads 1.2x (Kalm) to 1.8x (the market) the reference's bounced light there
(the note at `GatherRayDirectSpec`: left, since the game's own picture is no darker for it, glossy surfaces through
Ray Reconstruction 0.96, 0.92 and 1.02 of the game's in the bar, on the deck and in Kalm; a gain of 0.7 at the hits
matched the reference within 2% and took Cloud's sword in the bar from 0.70 of the game's to 0.51). Metals: Kalm 5
tiles (+0.261); the bar +0.009 / +0.235 / +0.749 (6.8% of the specular light), the deck +0.002 / +0.190 / +1.049
(3.8%), the market +0.033 / +0.185 / +0.615 (19.6%): the same cause, recorded. (4) The rough dielectrics' bands
0.45-0.6, 0.6-0.8, 0.8-1 at the median: Kalm -0.008, -0.015, -0.011; the bar +0.020, +0.026, -0.011; the deck +0.036,
+0.047, +0.018; the market +0.030, +0.014, +0.006: at check 3's median mark everywhere (before the fix +0.31 to
+0.52 in Kalm). The characters' specular light at the median, reported: their metals +0.038, +0.148, +0.197, +0.010,
the rest +0.168, +0.007, +0.208, +0.026. (5) With the floor, the environment's diffuse light over the bake at the
median tile: Kalm -0.034, the bar +0.070, the deck -0.028 (the sums 0.935, 1.081, 0.961; with the fit before -0.015,
-0.015, -0.127, the deck outside the mark); the characters' and props' -0.082, +0.166 (+0.146 at a gain of 1.15:
the rays' own light, not the floor's), +0.031; the market's bake is not comparable (the capture's sunset against
our day lamps). (6) Through
Ray Reconstruction, the whole view over the game's own: the bar 0.993 (before the session 0.954, with the fit before
0.953), the deck 0.884 (0.824, 0.821: still under the mark, by its rough surfaces 0.80 of the game's), Kalm 0.950
(0.986, 0.964), the market 3.00 (not comparable); fireflies above 5x none on any scene; the tiles' pulsing at the 90th
percentile 1.41% against the control's 1.43% (the bar), 1.39% / 1.43% (the deck), 0.71% / 0.61% (Kalm: 1.16x),
0.93% / 0.92% (the market); the characters' metal jitter 7.3% / 9.2%, 10.0% / 11.3%, 3.8% / 3.3% (1.16x), 4.5% / 5.6%;
the bar's skin 2.6% / 2.1% (1.28x on 1,734 pixels; 3.0% / 2.3% before). The pass's cost: `PathIndirect` +0.13 ms in
the bar and +0.20 ms in Kalm at 1080p (the rough surfaces' lobe rays and the asked starts).

(7) In game: the installed build at the save's place on the route `wait:3,:6@12,wait:3,:1.4@26,wait:3,^w:5,wait:3` (an
orbit, a look down the hall, a sprint), filmed (`../tools/route_ab.py --film`), beside the close-out's build and the
game's own lighting (`toggles=enabled=0`) on the same route. Our passes in every frame: 2,056 of 2,056 frames judged
to fit (2,488 of 2,488 in the film with the long rest). A tile's light 1 s after the camera stops, among the tiles
that hold still at the step's end (people move theirs under any lighting: `tools/tile_ratio.py`'s last column): more
than 10% off the settled light 5.4% after the orbit (the close-out's build 3.6%, the game's own lighting 0.7%), 6.8%
after the look (8.2%, 3.4%), 12.9% after the sprint, where the camera still settles (17.0%, 9.0%); at 1.5 s 2.2%,
1.9% and 4.4% (the game's own 0.3%, 1.7%, 3.6%). Not the mark at 1 s: one still tile in twenty is off then, by 13-18%
at the median (the bar's shelves under, its lit front and the far rail over); from 1.5 s on ours stands where the
game's own does. The noise at rest, in four boxes of the save's view that hold no people: median 0.0006-0.0008 PQ and
the 99th percentile 0.0015-0.0033, in the close-out's build 0.0006-0.0008 and 0.0014-0.0034, with the game's own
lighting 0.0005-0.0010 and 0.0007-0.0039 (0.01 is a just visible step); the whole picture with its people 0.0009 /
0.021 / 0.081 at the median, 95th and 99th percentile (the close-out's build 0.0009 / 0.019 / 0.069, the game's own
0.0007 / 0.014 / 0.051). The wall: the clean patch reads 9.0-10.1 nits from the rest's second frame through its 12 s
(the game's own lighting 9.0), where the fit and pacing before gave 5.1, 21.2 at 3.2 s and 6.8 after; a tile's slow
swing through that rest (half-second means, largest over smallest) is 4.5% at the median in the three films alike. At
rest a 10 s window begins 30 rebuilds, of which 15 find the cut unchanged, 15 are left as only coarser and 0-1 are
built (54 built with the same pacing and every cut taken); 3-4 groups hold a finer cut, the memory in use as before
(soup 175 of 511 MB, BLASes 381 of 1024 MB; 168 and 368). The long frames, unfilmed, three runs a build by turns
against the close-out's build with its pacing (`../tools/route_ab.py --arm old:addon=...`; with the monitor off
PresentMon records nothing, so by the add-on's Frame spikes lines): one late present a run in both, 14-24 ms over the
presents round it (the close-out's build 15-26), the slowest 32.2-41.8 ms (32.0-43.4). The mean present is 18.56 ms
against 18.27: +0.29 ms for the session's work (our GPU time 7.21 against 6.95 ms a present: the pixels' light +0.19,
the cuts' compares +0.06).

(8) `run_tests.sh --gbv`: 34 of 34 pass with `pt_reference` (Kalm, 64 frames) among them, the outputs as the
baseline but `manager`'s (its F) and three reported lines of `probes_rr` within their run-to-run spread;
`check_fast` and the session tools' tests pass.

Left, recorded, none of it a first-time viewer's: the cascades' light at the glossy rays' hits (check 3: glossy
dielectrics +0.08 to +0.15 at the median tile off Kalm, metals +0.19 to +0.26); the deck's whole view 0.88 of the
game's own through Ray Reconstruction (its rough surfaces 0.80); the tails with the floor (the bar's 90th percentile
tile +0.60 over the bake, Kalm's 10th -0.30: a pixel whose rays are closed gets no floor); 0.6-0.9% of the
environment's pixels under a tenth of the reference; the characters' and props' specular light where it is over
(+0.15 to +0.21 at the median tile) and, in the bar through Ray Reconstruction, their cloth 1.51 of the game's at the
median pixel (1.05 in sum) and Cloud's sword 0.69 with its highlights capped (0.42 in sum, 1.9 stops of contrast
against the game's 3.6), both as before the session; the bar's skin jitter 1.28x the control's on 1,734 pixels (the
verifier's level for skin and for the market is no measure, `docs/rr-offline.md`); one still tile in twenty 13-18%
off 1 s after a turn; the hybrid mode keeps its ray start, and with it the dark band along Kalm's flower bed; a lamp
at the picture's edge that the game switches on while the camera stands comes unfaded (`entered()` in `lamps.cpp`;
not observed); the lamps' light textures are not in the path-traced direct light (the bar: 0.08% of the view's lamp
light, up to 4x in the 2.4% of tiles next to 3 textured lamps); a rebuild that makes some of a group's meshes finer
still takes the coarser cuts of its others (it decodes the whole group from what the game holds), and a late
coarsening begun within `SurveyEvery` frames of a group leaving the view waits for the base pass.

**Stage 8: release.** README, settings, Nexus page and zip. Every public step needs the user's OK. Before it: the
lamps' ring on a PC without a GPU upload heap (Resizable BAR off; RTX 20 cards have none) copied into video memory each
frame, where build 46 leaves it in system memory (session 80: a crowd of lamps 3 ms slower there).

*Build 65 (brief, 2026-12-06): the lamps copied into video memory.* Without a GPU upload heap the ring stays an upload
heap the CPU writes, and a second ring of the same slots in video memory (a default heap, at rest in COMMON) takes a
slot's bytes (its lamps and grid) by one copy in the command list of the trace that first gives it; the trace and
every pass after it (the pixel light, the screen probes, the reflections, through `g_lamps_last`) read the copy. The
copy stays good until UploadLamps writes that slot again, so a slot given for many frames (the tests) is copied once.
In a probes block (RecordBegin to RecordEnd) the video ring is a shader resource; the copy moves it to COPY_DEST and
back. With a GPU upload heap nothing changes. `probes_test --lamps-copied` takes the new path on this PC; the log's
Device line and the test's ring line name the three ways.
Checks: (1) 9367 (`--day-lamps captures/lights_f9367 --floor 96`, as build 46): the light the same to the last digit
copied as from the GPU upload heap, with the 130 and with 390 near-dark beside them (`--gone-lamps 3 --gone-live`);
(2) their cost copied within the runs' spread of the GPU upload heap's (3.1 and 3.9 ms), far from system memory's (7.0);
(3) the suite under GBV as its baseline but the ring line, and probes_test whole with `--lamps-copied` under GBV with
no validation message; (4) in game with the copy forced (a test setting), the log's Device line says so and the frame
and the frame time are as with the GPU upload heap, no device removed.

*Build 65 (2026-12-07): passes all four.* (1) Copied, the light is the GPU upload heap's to the last digit, and system
memory's too, in all 18 runs (9367, the 130 lamps and the 520, three ways, three interleaved rounds:
`captures/f9367_runs/b65_*.txt`). (2) The RR form's light with the floor, the medians of three: 130 lamps 3.04 ms
copied, 3.05 GPU upload heap, 3.07 system memory; 520 lamps 4.01, 4.01, 4.11. System memory no longer costs build 46's
3 ms here, but the code still reads across PCIe at every hit. Build 46's own test, rebuilt and run today, still gives
7.0 ms from system memory against 3.9 from video memory. A bisection puts the drop at build 53 (7.0 at 8ac72ed, 4.1
at b86b368). Build 53's bounce cache is off in these runs, and the light and the reads are the same. Only the pixel
shader's code changed, and it now hides the PCIe latency on this card. How much it hides depends on the compiler and
the GPU, so the copy stays. (3) The suite under GBV is as its baseline but for the one line CLAUDE.md lists as varying
(the bounce cache's tiles, 0.88% against 0.91%); Kalm has no lamps there. probes_test on 9367 with the lamps copied,
under GBV, gives no validation message: the default run (the trace and the pixel light), `--gather --screen-probes 16`
and `--reflections`. (4) Session 104 at The Hold's bar (`captures/session104/`): with `LampsMemory=1` the Device line
reads "the lamps copied into video memory (LampsMemory=1)". Against `LampsMemory=0` (the GPU upload heap), over the
same span after loading (45 windows each, 227 lamps kept): the frame 22.58 against 22.52 ms, our GPU time 9.57
against 9.53, the pixels' light 3.97 against 3.95. Each difference is within a run's own spread (the copied run's two
halves 9.55 and 9.60). ReShade's shots differ only on the people who moved (the still tiles' median 1.0009); no
device removed. PresentMon recorded no presents of any program and ffmpeg's grab hung (past midnight, the display off
it seems), so the frame time is the add-on's own count; `perf_session.py` now says so instead of a traceback.

*Stage 8 (brief, 2026-12-09): the launch.* What a player gets from one zip: Ray Tracing loaded, the path-traced mode
its default and NPC Motion's Ray Reconstruction its denoiser, in the combined add-on, on one Nexus page named for ray
tracing and path tracing with the other parts' fixes in its description (the user, 2026-12-06); the launch deprecates
the standalone add-ons (2026-12-09). First the user plays `s110-floor-pace-2` (the user, 2026-12-09: "Shouldn't I
play it first"): what they note is fixed before anything here. Then, each found out before it is built:
1. **As a player gets it.** Nothing in `src/` asks whether Ray Reconstruction runs, and NPC Motion's
   `RayReconstruction` is 0 in its code and its shipped ini: a player who loads the part may get our raw rays. RR on
   wherever Ray Tracing is loaded; where RR cannot run (another upscaler in the game's settings, a card without it, no
   `nvngx_dlssd.dll` on the game's path, no DXR 1.1) ours stays off, the game's lighting in place, one log line saying
   why. The shipped ini says what the code does: a key's value in it is the code's default (not so today:
   `CharacterRebuildFrames` 64 against 128; `CopiesMB`, `WorkMB` and `ScratchMB` 128 against 256), checked by
   `../tools/check_contracts.py`. Its text is for players (what a setting does, its range), the developers' notes kept
   in `docs/`; no test key in it (the session tools to add theirs to the installed ini); every key it binds does
   something in the path-traced mode (what Delete and Insert, the sun shadows' and the AO's, do there is to be found)
   and stands in `../docs/keys.md`.
2. **The DLSS file a player has.** The game ships `nvngx_dlssd.dll` 310.3.0, whose default is preset D; ours was
   judged with NVIDIA's 310.9.16 and preset F (`../NpcMotion/docs/ray-reconstruction.md`). The path-traced mode
   through the game's own file (`..\..\Backups\FF7Rebirth\2026-11-08-before-dlssd-310.9.1`) offline
   (`tools/rr_offline.sh`, `tools/verify_pt_offline.py`), in game only if the two differ; where F is needed, the
   README says how to get it, and NVIDIA's file goes in the zip only as its licence allows.
3. **Other PCs.** Only this one has run it (RTX 5070 Ti, 16 GB, a GPU upload heap). Without the heap: the route in
   game with `LampsMemory=1` (build 65's test). Video memory: the capture's budgets come to 1.9 GB (`CopiesMB` 128,
   `WorkMB` 128, `SoupMB` 512, `BlasMB` 1024, `ScratchMB` 128) beside the game's own at 4K; what we hold and the
   game's measured at the save's place, the bar and the deck (DXGI's budget and usage), the need stated in the README;
   below it the budgets smaller or the part left off with a log line.
4. **The log.** `src/addon_passes_lights.cpp` writes a line for each lamp that comes (210 on a route in the play
   notes): the lamps' news in the `LogSeconds` summary instead; Ray Tracing's lines counted on the route and at rest.
5. **What a player reads.** `README.md` (a player's part first: what it does, what it needs (an RTX card, DLSS in the
   game's settings, ReShade with add-on support, the video memory) and its cost here; installing, F2, the settings
   that matter, the limits a player could meet from stage 7 item 5's Left, switching it off and removing it; the
   developers' part after), `../Combined/README.md`'s row, `../Combined/docs/release-notes.md` for the launch's
   version, and the Nexus page's text and pictures in `../Combined/docs/nexus.md` (the game's lighting against ours at
   the save's place, the bar and the deck, from `../tools/route_ab.py --film` frames mapped to SDR, each labelled).
6. **The zip.** `../package.ps1 Combined` with Ray Tracing's `Load=1` (its `$off` entry gone at the launch); the
   notices complete for what is compiled in (the bounce cache follows AMD's GI-1.0 and NVIDIA's SHaRC, the lamps'
   reuse Wyman et al.: our own code, or its licence in the notices).
7. **The public steps**, each on the user's OK: the version (0.2.0: the tag `Combined-v0.1.0` is public already),
   the tag, the GitHub release, the Nexus page and its file, the notes on the four pages (2441-2443, 2498) pointing
   to it.
Checks: (1) the contract check passes, the shipped ini's values the code's; in game with NPC Motion's
`RayReconstruction=0` the game's lighting in every frame, one line in ReShade.log, no fault. (2) Through the game's
own DLSS file, offline against 310.9.16's: the whole view within 2%, fireflies above 5x none, the tiles' pulsing and
the characters' jitter at p90 no more than 1.25x; else the README's way to F. (3) With `LampsMemory=1`, the route in
game: no fault, the frame time and the picture within the runs' spread; our video memory measured and the need
stated. (4) Past the start's lines, the route and a minute at rest write the `LogSeconds` summaries alone. (5) A
fresh reader (an agent given only the zip's files and the page's text) installs, switches and removes it from them
and lists what was unclear: nothing left; nothing claimed that a measurement here does not show. (6) The zip holds
the add-on, its ini, `dxcompiler.dll` and every licence; `../tools/load_trace` traces it fresh and over the standalone
add-ons' inis; installed as a player gets it (its own ini, nothing else), the route filmed: our passes in every
frame, the noise at rest and the long frames as the installed build's. (7) GBV clean, every other test as its
baseline, `check_fast`, CI.

## Risks

- The meshlet format may be quantised or compressed and mesh streaming may evict data a BLAS needs; the scene only
  holds what the game has resident around the camera.
- Foliage needs opacity at any-hit; the Vegetation and Hair Fix's soft-edged hair fringe has no geometry of its own.
  Glass and other translucent surfaces are in our capture as solid triangles: they must not block the sun.
- Level of detail: our cut takes the finest resident LOD, while the game draws distant meshes coarser (capture session
  3: mostly 1-5% depth differences 13-60 m away, up to 11% at a grazing silhouette 27 m away). A shadow ray leaving
  the game's surface can hit our finer version of it: ray origins need an offset growing with distance, or a cut at
  the LOD the game draws near the camera.
- Cost at 4K on an RTX 5070 Ti, and VRAM next to the game's own.
- Game updates change shaders and buffer layouts.
- Until stages 2-6 land, the game runs without Shader Injector's SSGI, SSR and water changes.
