# Ray Tracing Plan (Stages 7–8)

Completed Stages 0–6 (builds 1–64) are archived in [archive/plan-stages-0-6.md](archive/plan-stages-0-6.md).

**Withdrawn since 2026-12-28:** wherever this page takes the brightness, a floor or a limit from the game's bake. Nothing of
ours goes by it any more ([the look's rules](look.md)).

**Stage 7: path-traced mode** (ReSTIR direct and indirect light), denoised by RR.

*Stage 7's plan (2026-12-07).* Today's light is a hybrid: the game's light draws give the sun's and the lamps' direct
light (its BRDF, our visibility: the sun's disc, Tier 2), our rays the rest (the RR form's ambient light with the
bake's floor, the reflections, the AO). The path-traced mode makes every light ours, a pixel's light one estimate a
frame for Ray Reconstruction (as NVIDIA's path-traced games feed it), switched against today's form:
1. Build 66: the direct light ours, offline. The game's light shaders (9367's DXIL: 5101 the lamps, 165072 the lamps
   with a light texture, 165067 the sun) transcribed into `src/direct/direct_light.hlsli`, every shading model they have,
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
*Build 66 (brief, 2026-12-07): the direct light ours, offline.* `src/direct/direct_light.hlsli`: a light's radiance toward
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

*Build 66 (2026-12-07): passes all six.* `src/direct/direct_light.hlsli` (with `src/lighting/game_surface.hlsli`: the shading models'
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
balance heuristic, no spatial or visibility reuse) wins (`DiInitial` and `DiShade` in `src/direct/local_shadow.hlsl`, shared
grid lookup in `src/lamps/lamp_grid.hlsli`). On 9367's 132 lamps (grid 27x11x11, 388 cm, up to 18 live lamps a cell; the 3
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

*Build 68 (2026-12-07, session 105, `025850d`): Stage 7 item 3 PASSED in game.* Fused single-pass `DirectLightPT` + `DirectLightFinish` (`src/direct/direct_light.hlsl`, `direct_light.hpp/.cpp`, 0 B `alloca`, 0 `f64`) wired behind `PathTraced` / `PathTracedKey=231` / `path_traced=0|1`. Skips the game's local lights, local shadow projections, sun light, and sun projections under `ReplaceWhereFits` while keeping `NoteLamp`, `NoteSunLight`, and `AtAoReader`, then adds `(lamps + sun) * PreExposure` into `OutTextureColor` UAV at `AtComposite` using `KeptList::remap()`, `probes::LastLamps()`, `PrevView`, `PrevSurface`, and SSR's `GBufferVelocityTexture`. Offline on 9367: 256-frame tiles 0.9901 / 0.9998 / 1.0045 (view 0.9985), 32-frame noise 0.0805 / 0.4529, corr -0.075 / -0.074 / 0.097; 0.380 ms on 132 lamps and 0.860 ms on 528-lamp crowd (-11% vs 2-pass Build 67); GBV 31/31 clean. In game at The Hold's bar (session 105, 227 lamps, 4K HDR10, 2 interleaved rounds): total frame 22.01 vs 22.05 ms (our GPU 8.85 vs 9.22 ms: `direct light 0.700 ms` replacing `sun 0.155` + `local shadows 0.891`, -0.37 ms while shadowing all 227 lamps); `pt2/hybrid2` 64 px tiles 0.9557 / 0.9984 / 1.0244 (view 0.9846); PQ std median 0.00065 vs 0.00063, mean 0.00120–0.00156 vs 0.00163–0.00250, p99 0.0122–0.0218 vs 0.0263–0.0660; zero device removed. Build 68b reads all 8 G-buffer/AO/ThinFilm SRVs directly from `Composite`'s own bound descriptor table (same heap as `OutTextureColor`), eliminating the 1/228 descriptor-heap-wrap skip (727/727 passes, 0 skipped).

*Build 69 (2026-12-07, session 106, `e6c7a0e`): Stage 7 item 4 PASSED in game.* Unified 1-path-per-pixel BRDF-sampled indirect (`PathIndirect` in `src/indirect/probes.hlsl`, `probes::RecordPathIndirect`, `kProbePathIndirect` 54.8 KB / 6,566 IR ops / 0 B `alloca` / 0 `f64`), replacing `PixelLight`, `PixelLightExtra`, `ReflectRr`, and `ReflectRrChar` when `PathTraced=1` (toggle `path_indirect=0|1`). Probabilistically picks GGX VNDF specular ($p_s$) vs cosine diffuse ($1-p_s$), writes diffuse (+ bake floor fit on raw conditional `rad`) to `EnvironmentIrradianceB` and specular + `SpecularHitDistance` to `reflections::Buffer()` for `ReflectRrOut`. In game at The Hold's bar (session 106, 227 lamps, 4K HDR10, DLSS RR): total frame 19.00–19.15 ms (52.6 fps) vs 22.05 ms (45.4 fps) hybrid (-3.05 ms / +7.2 fps / +16%), our GPU 5.86 vs 9.22 ms (-3.36 ms: `PathIndirect` 2.85, `DirectLightPT` 0.70, `ReflectRrOut` 0.11; 1,240/1,240 passes, 0 skipped); `pt_full2/hybrid2` 64 px tiles 0.9824 / 1.0422 / 1.1403 (view 1.0161); PQ std med 0.00063, mean 0.00119, p99 0.01277 (lowest of all 5 steps). Build 69b (session 107) fixed two motion-only artifacts found in active sprint + camera orbit (`captures/session107_motion`): diffuse rays now use `emissive_cap = 0.0` (matching `PixelLight`) and 1 m cascade reach (`char_reach = 100.0`) on characters (`kind == 2`), and rough dielectrics (`roughness >= 0.70 && metallic < 0.10`) reuse the weight-`1.0` cosine ray (`p_s = 0.0`, glossy clamped to `[0.25, 0.90]`), eliminating orange emissive dots on NPCs and bright specular specks on Cloud's dark pants (`captures/session107_motion3` verified clean). Build 69c (session 107) added an unbiased 2-sample 16-candidate RIS fallback on freshly disoccluded pixels (`!got_prev`) and relaxed `by_motion` surface agreement (`dot >= 0.75`) in `DirectLightPT`, cleaning up disoccluded-face blotchiness behind moving foliage (`captures/session107_motion5`, 31/31 GBV PASS).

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
mean (`src/lighting/ggx.hlsli`, `GgxMeanWeight`), and a rough dielectric's one ray comes from a mixture of the two lobes for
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

Left, recorded, none of it a first-time viewer's: the cascades' light at the glossy rays' hits (cured 2026-12-29:
recon.md, "The light on what a reflection shows"; check 3 then: glossy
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
coarsening begun within some 9 frames of a group leaving the view (a survey's pace, `SurveyEvery`, and its readback)
waits for the base pass.

*Stage 7 item 6: light from what glows (built 2026-12-09 to -12, sessions 110 to 112; taken out 2026-12-28).* Every glowing
prop of our scene was a light: found on the GPU, cut into pieces, kept in a list with a light tree over it, and at every
pixel one piece was drawn by a walk of that tree and one ray traced to it. Lamps found in the picture do that work now by
the ways of the game's own lamps (`docs/look.md`, rule 4; `src/lamps/found_lamps.cpp`): they need no scene of ours, no tree and
no ray of their own. The code, the briefs and all numbers are in git (`fb5aecf`: `src/glow*`, this file). What is worth
knowing before anybody samples glowing surfaces again:
- *It was right.* On 9367 the environment came within -0.004 of the reference at the median tile, a lone lantern had 0.98
  of its light. A shadow ray to a point of its bounding sphere gave 0.68: its own frame and housing stood where the glass
  shows. The direction has to be drawn in the sphere's cone and the glow taken where the nearest hit is the prop itself.
- *What it cost.* 0.39 ms on 9367 at the end and 0.54 ms in the ship's hall (185 glowing props, 896 pieces), from 1.04.
  The ray took 0.16 of the 0.39, the walk down the tree 0.11, bound by the chain of its loads. Sorting the pixels by where
  their walk led bought back about half of what sorting cost. Skipping samples at a chance saved nothing: a wave waits for
  its slowest lane.
- *A grid was no good*, for each piece carried its whole prop's reach: 26 m cells with every light in each.
- *In the lamps' reservoirs* (ReSTIR, a sample either a lamp or a glowing piece) it cost 1.0 to 1.5 ms more and made the
  lamps' own light noisier. The lamps reached a third of the pixels that glow lit, so few rays served both.
- *Most samples went to lights that nobody saw*: two glowing discs under the ship's deck had three quarters of them. Each
  light's visibility learned from its own samples' ends (met over drawn, a mean that halves every frame) cut the specks by a
  sixth to a third at no cost.
- *Thin pieces made specks*, found with few of the directions in their sphere's cone. Half the samples toward a point at
  random in the piece's box, the density the mean of both ways', cut that excess to between a third and
  two thirds.

**Before the launch (the user, 2026-12-10: nothing known waits for after it).** Each measured, then fixed or ruled out.

*The glossy hold through a fast turn (brief, session 112).* The hold's mean takes 1/16 of a frame once settled and steps
with the light's level where the others' mean leaves the one kept by a quarter and three times its noise; below that a
light that changes over a turn trails by up to a quarter of its level (`docs/recon.md`, the hold's Left). The rule: the
share follows how the light trends: the others' departure from the mean kept, as a mean over about the last four frames,
in units that steady light reaches a third of the time at one standard deviation (1.134 times their standard error, at
least 2% of their level), raises the share from 1/16 at 1 to 1/4 at 2 (times the trend squared), back as the trend
fades (`HeldShare`; the trend in the hold's word's top byte). Checks, the hall's route (a fast look and runs with
turns), four arms by turns (the trend and the share fixed, pt_debug 262144, each with the hold on either colour of
squares) with the per-frame ledger (`GlossyMotionLog`, its frame lines now with the frame's traced and kept light):
(1) through the turns the slow part of the traced less the kept (its 9-frame mean, over the level) at most two-thirds of
the fixed share's; (2) at rest within 10% of it; (3) the means' light 0.98-1.00 of the traced; (4) the held squares'
specks and grain through the runs within 10% of the fixed share's.
Results (`s112-glow-box`, three runs an arm by turns). The ledger: the slow part through the turns 0.092 with the trend
against 0.099 fixed ((1) not met), at the rests after the runs 0.048 against 0.061, at the quiet rest after the look
0.018 against 0.016 ((2) not met there: +14%, the fast part +5%), the means' light 0.962 against 0.967 of the traced
through the turns ((3) met by neither). Those three judged the wrong thing: the ledger's traced light holds the rare
bright rays the mean bounds by design, 4-7% of the light through a turn, a gap no share closes, and most of its slow
part there. What shows is the squares: the held squares' light over their traced neighbours' a step, 0.980-1.013 with
the trend against 0.936-1.075 fixed (the mean departure 0.5% against 2.1%, the runs' spread smaller), their specks and
grain alike ((4) met: specks 0.73-0.96 of the traced squares' through the turns either way). Kept.

*The hall's long CPU frames (findings, session 112).* The frames 10 ms or more over the median at the same places in
every run run the game's own tasks (`docs/recon.md`): `b38904` is a tick of the game's that hands the frame's time to
several managers of its field, one of which (`b38bf8` to `db5cac`) takes one to three items a tick from a pending set
(one where a flag of a game object's at +0xa62 is set) and, for its nav switching volumes (`EndNavSwitchingVolume`),
runs `f8ecc0`: for each of the volume's categories seven queries through a virtual call on its member at +0x260, each
result handled (`f8ede0`). The game spreads that work already (by items a tick); what one item costs, and whether one a
tick would spread a slow frame's, the sampler's stacks say (brief: `route_ab.py --watch cpu` on the hall's route, three
runs; `cpu_hitches.py --game "thread #0"`). Result: no engine setting governs either cost, and neither is ours. In
three runs on the build of 2026-12-11 the route had 1, 3 and 0 frames 12 ms or more over its median. The nav work
came in one run (three frames, about 10 ms each, under one volume's queries: `cpu_hitches.py --under f8ed6e`, geometry
of the game's own), the first turn's pipelines in one (33 ms; the engine's pipeline cache starts paused, SCSKiller
warms the driver's). Left as the game's (`docs/recon.md`, "Frame-time spikes while running").

*Pop-in candidates (brief, session 112).* "Lighting noticeably pops in as I run around": the lamps were fixed
(`docs/recon.md`, "Lamps that come into view"); left unmeasured: environment groups found late (a full survey every
60 frames, `SurveyEvery`), the bounce cache's convergence, the game's own geometry streaming. Measure: the hall's route
filmed whole (a quarter size, every third present), three arms by turns: as installed, `SurveyEvery=4`, the game's
own lighting (`enabled=0`: what the game itself pops); `tools/film.py`'s pops (a tile's step that stays) a run. A
candidate is ours where our runs pop more than the game's own, and the survey's where 4 frames pop less than 60.
Results (`s112-glow-box`, three runs an arm by turns): pops 103.7 a run as installed, 103.3 with `SurveyEvery=4`,
163.3 with the game's own lighting, fewer than the game's own in every step of the route: no candidate is ours, and
the survey's pace changes nothing. What the pops miss is light that settles (`tools/tile_ratio.py`: the tiles that
hold still, more than 10% off their light at the step's end): after the route's first look down the hall 43.5% of
them 0.1 s in, 30.7% at 1 s, 16.1% at 2 s, 6.4% at 3 s (the game's own 4.2, 3.1, 2.5, 1.9); after the same look 9 s
later 31.5, 15.6, 7.7, 3.1. Which of ours (batches F to I, two or three runs an arm): with the game's own ambient light
in place of ours (`gi=0`) 6.5, 3.9, 3.1, 1.6, so it is all the ambient light's; the game's own reflections in place
of ours took a quarter of it, its lamps none; without the glow lights, the floor or the bounce cache, or with the
survey every 4 frames, the same (those still tiles counted the people; without them the floor and the survey's pace
take half the first look's: "Light that comes back with the view", 2026-12-12). Its too-bright and too-dark tiles fall by half about every second (1.4 s, some 65
frames at the films' 46 a second) in every arm. A camera cut on demand with the camera still (capture toggle `cut`:
Ray Reconstruction's history anew, our world caches kept) gave the repeat look's settle: 20.4, 9.4, 4.5% (the game's
own through the same cut 4.1, 3.5, 3.7), mostly too dark (those tiles at 0.84 of their light 0.25 s in, 0.90 at 1 s).
So a look's settle is Ray Reconstruction building its history again on our ambient light, one ray a pixel, darker
until it has: it takes the rare bright rays for noise while its history is short. The first sight adds tiles too
bright for the same while (the bar's shelves, the far wall: smooth, metre-wide patches), not yet placed.

*Fresh history (brief, session 112).* Where Ray Reconstruction has no history of a pixel, our ambient light reaches
it as one ray's sample, whose rare bright rays it takes for noise until some 65 frames have come: give such a pixel
an estimate without that tail. Candidates: more rays while its history is young; the bounce cache's light at the
pixel's own surface blended in and faded out as the history grows. Judged offline first (the bar's capture through
`rr_frames.exe` from an empty history: each tile's light at frames 1 to 64 against the settled frames'), then in
game by batch I's cut and batch G's looks. Checks: (1) the still tiles more than 10% off 1 s after a cut and after a
repeat look at most half what they are (9.4%, 15.6%); (2) the settled picture as before (the tiles' median within 1%
of the build before, offline at the last frames and in game at a rest's end); (3) no frame-time step: the hall's
route's spikes as the build before's (three runs an arm by turns, unfilmed); (4) the first sight no worse.
Results, offline (the bar 8760 through `rr_frames.exe`, an 80 px tile's median against the run's own frames 241-256,
the share of tiles more than 10% off at frames 1, 4, 16 and 32; a cut with the bounce cache emptied, `--rr-cut-at 0
--rr-cut-cache`, is the cold cut) and in game (three runs an arm by turns). (a) More rays while the history is young
failed. Ray Reconstruction settles at a level that follows our input's noise (darker the noisier: four rays over one
+7.8% at the median tile in game), and the settle's length follows it too (steady rays through batch I's cut, batch
L: one 21.2, 10.0, 6.1% at 0.1, 1, 2 s, four 11.2, 3.4, 0.0). Rays that fall back to one when a pixel's history grows
old (two or four for 32 frames, each pixel's age kept through the view's moves and its size's changes) hand RR one
ray's level later, reached over the same settle: at 1 s after the cut 8.3 and 9.3% against one ray's 8.6 (batch J);
taken out. So check (2) as written cannot hold for a change of the input's noise; restated: the input's mean as
before, the level within 1% or moved toward the reference. A net over the screen in place of white noise a pixel, and
rays given where the light varies, settled no sooner. (b) Offline a cut also showed our caches' cold start: the cold
cut 28.3, 18.0, 10.1, 4.2 against 15.1, 8.8, 5.0, 2.0 with the cache kept; RR keeps the cut's first frames (started 8
frames late, the cold cut 16.0, 11.1, 6.4, 3.4); the floor is not the slow part (without it every case worse). Three
faults (`docs/recon.md`, "The bounce cache's cold start"), fixed: a cell's first update is its light at once; a miss
is lit as the update lights a cell (one more hop of the gather's own loop), the update's own rays' misses too; cells
unasked for kept to 4096 frames, a full bucket's stalest giving its slot. The cold cut 16.5-16.7, 11.0-11.5, 5.9-6.5,
3.2-3.3 over two runs (a cold start varies from run to run; the warm 15.1, 9.4, 4.9, 2.2); without the update's hop
17.1, 11.1, 6.1, 3.0, with neither hop 29.9, 15.4, 8.6, 3.5. (c) In game nothing moved (batch M): the cut's still
tiles 9.2% off at 1 s against 9.1, the repeat look's 15.5 against 14.8, the first look's 30.7 against 31.3; the
settled level the same (the tiles' medians 0.996 of the build before's, its A/A 0.992-1.008). Check (1) not met: in
game our caches are warm through a look and a cut, and what shows is RR's settle on one ray a pixel, which the input's
noise sets (a); checks (2) and (4) met; (3) met for the spikes (the hall's route unfilmed, three runs an arm by turns:
stalls 0-46 ms a run against 0-61, the slowest frame 28-48 ms against 29-42), but the median frame is 0.18 ms longer
(19.63 against 19.45 ms, every run above), where offline at rest the passes cost 0.05 ms more (4.05 against 4.00 at
the bar): the rest comes with motion, where cells are new and the hop runs (not measured apart). (d) Found on the way: 3 of 20 hall runs went white for seconds, a
section's running mean past its cap (`docs/recon.md`, "The picture gone white"); fixed, none in 8 runs after.

*Steady noise (brief, session 112).* What lets RR settle sooner is an input with less noise all its life (above, a).
The bounce cache's health (`tools/health_lines.py`, 8 hall runs) shows one source: a cell's update meets a glow
light's sample of up to 4.6·10^6 (the update's brightest in 41 of 48 windows, the lamps' at most 400, no glow light
brighter than 274 nits: the sample's chance far below its light's share at that cell), the brightest cells near
their clamp (57,000 of 60,000) and some 67,000 a window stepping past 8x their last light; a pixel ray that meets such
a cell is a bright ray RR must average out. A lead: the tree's learned scale (down to 1/256, from what the view's
pixels show) also picks the cells' samples, which the view does not show. Measure first, offline at the bar with the
glow lights and their learning (`--glow --rr-glow-learning`: the settle runs above had neither): each pixel's light
over frames against its mean, as installed and with the cells' glow samples drawn without the learned scale, and the
share of that noise from cells past their usual light. Checks: (1) the still tiles more than 10% off 1 s
after a cut and after a repeat look at most half (9.2%, 15.5%); (2) the input's mean as before, RR's level within 1%
or toward the reference; (3) no frame-time step (as above); (4) the glow lights' sparkle (`pt_glow`) no worse.
Measured (E1, the bar through a warm cut, our input's frames 64-207 by pixel): the lead does not hold there. A pixel's
deviation over its mean 1.27 at the median with the glow lights learned, 1.28 unlearned, 1.22 with none; a frame past
5x its mean 1.28%, 1.28%, 1.24% of them; the cells' outliers the same in all three (once past 10x their settled light
7418, 7407, 7635 of 134,000; none past 1000x the median cell) and RR's settle too (frame 4: 9.2, 8.9, 9.7% of the
tiles off). The bar has no light at the learning's floor (the least factor 0.023), so the hall's samples of 10^6 may
still be the floor's: checked in game when the hall is measured again. What sets RR's settle is the one ray itself.
E2 (the same run, five ways; `--bounce-test` bits, taken out after): the share of tiles more than 10% off at frames
1, 4, 16 and 32 one ray 16.1, 10.6, 6.0, 3.1; two rays a pixel (stratified) 8.3, 4.2, 2.2, 0.7; four 4.9, 1.9, 0.9,
0.0; RR's settled level over one ray's +2.9% and +4.8% at the median tile (in game four +7.8%), its flicker over 16
frames in a row (8 px blocks) 0.0019 and 0.0017 against 0.0021 (those levels wrong: below). The ray blended at a half with its own surface's
cell (the update's bounced light, a mean of 32) failed: the input's noise down (a pixel's deviation over its mean
0.78 against 1.27) but RR settled no sooner (22.1, 19.7, 11.9, 4.5), its picture flickered 2.6x as much in blocks
(the cells' own noise: a mean of 32 rays, shared by every pixel of a cell and changing slowly, is what RR keeps), and
the input's mean fell 3% against four rays' (15% in the corners); only the far rays blended (past two cells, the near
and what meets a character or prop whole) the same. So the input's noise must come down by rays: two cost 0.9 ms
in game and four 2.7 (batch L's GPU time, 4.37, 7.05 and 17.1 ms for one, four and fifteen rays: 0.9 ms a ray).
E3: rays a pixel as its own surface's cell's one-ray spread asks (the variance over the mean squared of the cell's
bounced light, a mean at its light's 1/n), where the light is long-tailed and not elsewhere, against two and four.
First the floor's fit was found taking E2's mean of the rays where any was open over their mean openness: it fitted
the floor about twice as high (B 11% brighter with four rays, 0.1% once the fit takes the first ray alone, as one
ray's fit does). Fixed, at frames 1, 4, 16, 32: one ray 14.8, 9.0, 4.8, 2.2; two 10.3, 5.3, 2.5, 0.7; four 6.7, 3.2,
1.0, 0.2; by the spread 5.2, 2.9, 0.6, 0.1 (to a variance of a half the mean squared) and 5.2, 2.6, 0.5, 0.2 (to
one). RR's settled level over one ray's at the median tile +0.1, +1.0, +0.4, +0.5% (so batch L's +7.8% in game was
most likely the same fit's), RR's picture over its own input's mean 0.962 to 0.967 in every arm; the flicker 0.0017
to 0.0020 against one ray's 0.0021. The cost offline (the passes at the bar, three rounds by turns): one ray 4.20 ms,
two 5.18, four 7.5, by the spread 12.2 and 11.1: the bar's light is long-tailed nearly everywhere, so the spread asks
for eight rays where four do as much. Rays a pixel it is, the same everywhere. Batch N in game (`s112-rays`, the
capture toggle `bounce_test`, three runs an arm by turns): the cut's still tiles more than 10% off at 0.1, 1 and 2 s
one ray 21.0, 9.2, 4.5; two 15.2, 6.6, 2.0; three 13.9, 4.4, 0.3; four 12.3, 2.9, 0.0. RR's settled level over one
ray's +2.0 to +2.3% at the median tile (the arms' A/A within 1.2%): toward its input's mean, which the rays leave as
it was (offline RR's picture 3.6% under that mean with one ray, 3.2% with four). Our GPU time 7.86, 8.99, 9.97 and
10.78 ms a present with one to four rays (their light at the pixels 4.60, 5.67, 6.62, 7.57). The repeat look moved
little: 15.3% at 1 s with one ray, 12.3 with two, 11.1 with four (nine runs over batches N to P, 9.7 to 14.7); the
first look 29.5 against 24. So check (1) holds for the cut with three or four rays and for the look with none: what
slows a look is not the input's noise (the next brief). Taken: four rays a pixel at the high quality, the release's
(one at the low and medium, eight at the ultra: `probes::SetPathRays`, the capture toggle `path_rays`, probes_test's
`--path-rays`), the floor's fit from the first ray alone. Built (E5, the bar as E3), at frames 1, 4, 16, 32: one ray
16.1, 10.3, 6.2, 3.2, four 5.9, 2.9, 1.2, 0.2; RR's level +1.0% at the median tile, its flicker 0.0018 against 0.0022;
the passes 7.66 ms against 4.18 offline. Through a cold cut (E7, the cache emptied at the cut) 8.8, 4.6, 1.2, 0.2
against one ray's 16.0, 10.0, 4.9, 2.1, the picture's 5th and 95th percentile tiles at the first frame 0.95 and 1.11
(one ray 0.92 and 1.16); such a frame's pass 16.1 to 18.4 ms against 7.4 warm (one ray 6.1 against 4.0), the frames
after it warm. The gate: (2) the tests moved where the rays do (`probes_rr`'s stretch of tiles 3.26% -> 2.97%,
`pt_reference`'s environment against the reference -0.038, -0.008, +0.048 at the 10th, 50th, 90th percentiles against
-0.039, -0.003, +0.046, `pt_glow`'s -0.129, -0.009, +0.128 against -0.235, -0.022, +0.209); (4) `pt_glow`'s sparkle
shares are frames past 5, 20, 50x a pixel's own mean, which four rays change (its glow tiles 73.6, 28.0, 7.6% against
77.2, 18.8, 5.9, the control's 97.1, 42.1, 15.6 against 99.7, 51.0, 11.2): judged by what shows instead, the look
route's specks in game (`tools/film.py --specks`, steps 2 and 6 of batch N's films, three runs an arm) 0.22 a frame
against one ray's 0.34, their pixels 0.27 against 0.55; (3) the hall route unfilmed by turns (`s112-final` against
`s112-rays4`, three runs an arm): the median frame 19.64 -> 23.04 ms, the frames through the route's four turns over
their run's median +2.2 ms against +2.1 (the GPU's +2.0 against +1.7), the slowest 1.45x the median against 1.46x,
frames 1.35x the median or more 3 a run against 7; its four frames past the report's 10 ms line (none before) are the
same share of a frame 17% longer. Tried and taken out (E6): only a pixel's first ray lighting a hit with no cell's
light, a further one's left out of the frame's mean (to spare its hop on a view's first frame): the rays that escape
were kept and those that met places first seen dropped, so a cold cut came out 75.2% of the tiles off at its first
frame and 30.7% at its 8th, too bright (the 95th percentile tile 1.72), some 60 frames to settle.

*Light that comes back with the view (brief, session 112).* With four rays a pixel the repeat look's still tiles stay
11% more than 10% off at 1 s, 5-6% at 2 s, 3% at 3 s, where the game's own ambient light in place of ours (`gi=0`)
leaves 2.7, 2.8, 1.9 (batches O and P, three runs an arm by turns, every arm with four rays): with the game's
reflections in place of ours 11.5, 5.5, 3.0; with its lamps 12.1, 5.9, 3.2; without the glow lights 14.4, 7.1, 3.4;
without the floor 15.1, 7.6, 3.2. The route's turn is wide (the view between shares little with the look's), so the
look is new to Ray Reconstruction almost everywhere, as after a cut, yet a cut with the camera still settles to 2.9%:
the look differs in what of ours changes as the view comes back, or in RR's own settle after a turn. The slow tiles
lie on the bar's bottle shelves and along the counter's row of bottles and glasses (`tools/tile_ratio.py --map`):
props, which our scene takes from the game's draws, with their sections' learned albedo and glow; candidates too the
meshes cut finer as they come into view (654 a window in one run) and the bounce cache's cells there. Measure first:
our input (B before Ray Reconstruction) through the look, each tile against its own end, the props' pixels apart; if
it holds still, what is left is RR's after a turn (its guides). Checks: (1) the repeat look's still tiles more than
10% off at 1 s at most half (11%), the first look's too (24%); (2) the settled picture as before; (3) no frame-time
step.

*Light that comes back with the view (session 112, 2026-12-12): the floor a mean, every pass surveyed every 5 frames.*
The still tiles counted the people (one still at the end may have walked there 1 s in): `tools/tile_ratio.py`'s
pattern-held column counts the still tiles whose pattern held (a tile with texture, its pixels' spread 5% of its mean
or more, only where they correlate 0.9 or more with the end's). In a still view 0.2-0.6% of those are more than 10%
off (the start view), 1.4-2.0% in the look view 5-10 s after it came, the game's own lighting 0.3-0.7% after its
turns. By it the build before leaves the first look 20-27% off at 1 s, the start view looked at again 9-12%, the
repeat look 8-10% (batches V, AA, AB, three runs an arm by turns), and our input alone (capture toggle `rr_fresh`:
Ray Reconstruction's history anew at every present) drifted through the look too (batches R-T). Two causes:
- *The floor followed the view.* A cell's floor took 2% a frame of the fit of its pixels in view, so a 2 m cell seen
  from another side took another floor, and coming back had to learn its own again; held once set (`bounce_test` 32)
  the input's early drift halved. A cell's floor is now the mean of its newest 600 frames' fits, a frame counted by its
  openness (whole from 64 open pixels; `kFloorMemory`, `kFloorFullCount` in `src/floor.hlsli`): the start view again
  9.2 -> 1.0% at 1 s, the repeat look 9.9 -> 5.1, the first look 22.1 -> 13.9 (batch V; the game's own lighting 0.7,
  0.3, 0.4). Props' sections kept longer out of view (`SectionUnseenFrames` 3600) changed nothing.
- *What first comes into view stood a second in the neutral grey.* A material whose albedo is not captured yet takes
  0.35 (`src/lighting/albedo.hlsli`), brighter than most of the game's, and its group's capture rounds began once a survey had
  found the group, every 60 frames; the groups the shadow passes alone draw (off screen, casting into the view) waited
  for the same survey. Without the floor, the glow lights, the bounce cache or the lamps the first look was worse each
  time (batch X: not one light's), and its window's log named 158 materials captured. Every pass surveyed every 5
  frames (`SurveyEvery=5`, the code's default and the shipped ini's): the first look 20.3 -> 9.9% and 27.0 -> 11.5% at
  1 s (batches AA and AB), its too-bright tiles a third as many (17.4 -> 6.3%); the masked prepass and base colour
  alone every 5 frames 12.1%, the main view's passes alone 14.7%: the shadow passes' groups count too, so neither
  became a setting of its own. Our callbacks take 0.2-0.3 ms more a present on the render thread.
Checks: (1) the first look 10.7% at 1 s against 23.7% (both batches): met. The repeat look 5.7% against 9.1%, 0.63:
short of half. Its rest is mostly darker tiles (3.5% darker, 2.2% brighter, the still look view's own 1.1-1.4%), as a
cut with the camera still leaves them (2.9% at 1 s with four rays, `docs/recon.md`), and our input alone holds
through it (batch AD, `rr_fresh`: 1.4% at 1 s against its own 0.9% in the still look view, the game's own lighting
through the same 0.3%): the rest is Ray Reconstruction's settle after the turn on four rays, which recon.md's "Rays a
pixel must stay steady" leaves as it is. The first look's input still starts too bright (7.4, 3.7, 2.0% at 0.1, 1, 2
s, the game's own 0.2, 0.1, 0.1): the next brief's. (2) Settled, the
repeat look's view is 1.02x the build before at the median still tile (the A/A pairs within 1.6%), toward the bake:
our light at the fit pixels 0.92 of it against 0.91. (3) The hall's route unfilmed on the user's ini, three runs an
arm by turns: the median frame 23.11 ms against 23.02, frames 10 ms or more over it one a run (12 ms) in both, 6-10
ms over 14 a run against 11 (one run's 23, the others 9-10), the slowest 33.6 against 34.0, the turns' mean excess
+2.1 to +2.2 ms in both, no spike with ours in it: no step.

*A place first seen (brief, session 112).* Our input alone started too bright on the hall's first look (batch
AD): 7.4% of the still tiles more than 10% off 0.1 s in, 3.7% at 1 s, 2.0% at 2 s (the game's own lighting 0.2, 0.1,
0.1), on the bar's bottle shelves, the wall by the stairs and the plants. Ruled out, each filmed against 85b09e9 by
turns: captures sooner (rounds that move on at once, batches AE/AF; the capture's idle 10 frames instead of 120,
batch AJ: every material captured by +0.6 s, the first look through Ray Reconstruction 11.1% at 1 s against 12.5%),
the bounce cache's young cells (read from 8 samples on, batch AI: 14.6% against 13.2%; cells forgotten, the same),
the floor (batch AO, our input alone: off 3.5%, held 4.5%, against 5.9%) and the textures' variance (offline,
`--albedo-flat`: a cold frame as with the tiles). Found: every environment mesh the neutral grey (`albedo_off`, batch
AK) took the first look from 11.7% to 7.4% at 1 s, its too-bright tiles 7.1% -> 2.9%: the grey before a tile lands,
0.35, brighter than most of the game's (its settled picture 1.16x ours at the median tile). Change: until its
material's tile lands, an environment mesh's record learns its colour from the G-buffer where the sections' sampling
meets it (`src/geometry/learned_albedo.hlsli`: sqrt-coded 9:9:9 in the record, an eighth a sample, the first whole; in the sun
shadow and AO pixel passes and the path-traced mode's sampler), kept through a capture's rewrite of the records while
the table has no tile; offline (`albedo`) every environment pixel took its mesh's colour, 0.022 from the G-buffer's
at the median pixel against the tiles' means' 0.028 and the grey's 0.28.
Checks: (1) our input alone (`rr_fresh`, batches AN and AR, six runs an arm by turns): 2.8% at 1 s against 5.2%
(0.54), its too-bright tiles 2.1% against 4.2%; 1.0% at 2 s against 1.8%: about met. (2) Through Ray Reconstruction
(batches AM and AP): 9.4% at 1 s against 9.0%: not met. The game's own lighting through the same is 0.4% (0.2% at
the repeat look) and our input alone 2.8%: the rest is Ray Reconstruction settling our noise after a turn (the next
brief). (3) Settled as before: the median still tile 1.02x, the still view's flicker through Ray Reconstruction 14.8%
of its tiles past 5% against 14.7%, our input alone 45.2% against 45.8%. (4) The hall's route unfilmed on the user's
ini, three runs an arm by turns: the median frame 23.01 ms against 23.24, one spike a run in both (39-44 ms, nothing
of ours in it), our callbacks as before: no step.

*Our noise after a turn (brief, session 112).* Through Ray Reconstruction the hall's first look keeps 9.0-9.9% of its
still tiles more than 10% off 1 s in and the repeat look 6.5%, where the game's own lighting through the same keeps
0.4% and 0.2% and our input alone 2.8% and about 1.9%: Ray Reconstruction settles a clean input at once and ours over
1-2 s, longer after a turn than after a cut with the camera still (3.4% at 1 s on four rays, `docs/recon.md`). Its
guide (DLSS-RR Integration Guide 3.5) asks for less noise (ReSTIR GI named) and samples uncorrelated between pixels.
Our seeds are per-pixel white noise, but pixels share the bounce cache's cells (a running mean of 32: a cell's light
moves about an eighth of a sample's spread a frame, the same over every pixel that reads it), the glow lights' pieces
and the lamps' cells. First: which of our terms carry the noise it settles slowly, each term off in turn (the bounce
cache, the glow lights, the floor, the lamps): our input alone in the still view by 80 px tiles, and the first look
through Ray Reconstruction. Then the fix that term needs. Checks: (1) through Ray Reconstruction the first look under
5% at 1 s and the repeat look under 3%; (2) the settled picture as before, and against the reference
(`probes_test --pt-reference`); (3) no frame-time step.

*Our noise after a turn, the floor (session 112).* The floor moved: each cell held once it had a floor took the
first look to 3.5% and the repeat look to 2.1% (Ray Reconstruction's history anew at each turn's end in every arm,
against 7.5% and 5.1%). Every pixel a fit pixel helped the first look (6.5% against 9.0%), not the repeat look: a
2 m cell holds floor, wall and shelf, whose shortfalls differ, and a turn changes the mix. Now every environment
pixel fits, into its cell's slot for the way it faces (six, the bounce cache's axes; the characters' and props' slot
on its 4x4 stride as before), summed by the wave in 64 bits; the glow pass takes its sample's light off the same
slot by four bits of its start (`src/floor.hlsli`). Through Ray Reconstruction on the look route, no history
reset: the first look 8.8% against the installed build's 11.2% (four runs each; ten runs of the new 8.8%), the
repeat look 6.3% against 6.7%; a slot held no better (7.4% / 4.7% against 7.8% / 5.8%), a slot's memory of 48 or
16 frames worse (10.4% / 10.6%). (2) Against the reference the environment within its runs' spread (-0.053 -0.008
+0.039 at the 10th, 50th, 90th percentiles), the sums over the bake 0.920 (0.919); Kalm's hybrid form against the
bake 0.097 / 0.297 (0.097 / 0.299), at rest 0.0006 a frame at the median (0.0007). (3) The hall route unfilmed,
three runs each: 22.86 ms at the median against 23.08, the stalls alike; the hybrid form's light 0.19 ms more on
Kalm at 4K. What is left is no one term: the game's reflections in place of ours 6.6% / 5.6% against 9.8% / 5.9%,
eight rays a pixel 8.1% / 4.7% (three runs each; a run's spread about 2 points). Next: the bounce cache's cells (a
running mean of 32 that every pixel reading a cell shares) and our reflections' bright edges after a turn (the
counter's rim, the rails: brighter for 0.5 s, then settled).

*Our noise after a turn, closed (session 112).* Ray Reconstruction settles our input at once: with the camera
still and its history anew it is back within 0.6% of the still tiles at 1 s (offline from a reset 0.5% at frame
32), so the correlated noise its guide warns of is not what lingers (RTXDI's answer to that, a pixel's swap to
its unresampled sample by its stagnancy, would not touch it). What it averages after a turn is our input still
learning the place over its first second: its history anew 0.25 s after the camera stops leaves 6.5% at 1 s
against 8.2%, and our input alone, by half-second windows, is 5% off at 0.5 s and 3% at 1 s. A cap on a pixel's
diffuse light at 2-4x the bake's did not help (9.0-9.5% against 7.8%). The brief stops short of its numbers (the
first look 8.0% at 1 s, the repeat look 5.2%) because what is left is not seen: the bar's mural and shelves
10-20% under for under a second, and the user, on the installed build: "I don't see any" (2026-12-12).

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
the GPU, so the copy stays. (3) The suite under GBV is as its baseline but for the one line the test notes listed as varying
(the bounce cache's tiles, 0.88% against 0.91%); Kalm has no lamps there. probes_test on 9367 with the lamps copied,
under GBV, gives no validation message: the default run (the trace and the pixel light), `--gather --screen-probes 16`
and `--reflections`. (4) Session 104 at The Hold's bar (`captures/session104/`): with `LampsMemory=1` the Device line
reads "the lamps copied into video memory (LampsMemory=1)". Against `LampsMemory=0` (the GPU upload heap), over the
same span after loading (45 windows each, 227 lamps kept): the frame 22.58 against 22.52 ms, our GPU time 9.57
against 9.53, the pixels' light 3.97 against 3.95. Each difference is within a run's own spread (the copied run's two
halves 9.55 and 9.60). ReShade's shots differ only on the people who moved (the still tiles' median 1.0009); no
device removed. PresentMon recorded no presents of any program and ffmpeg's grab hung (past midnight, the display off
it seems), so the frame time is the add-on's own count; `perf_session.py` now says so instead of a traceback.

*Stage 7 item 7 (brief, 2026-12-13): the lamps the game has not drawn.* The user, 2026-12-13: is light from what is
out of view not ray tracing's main gain over screen-space effects? Our scene already holds what is out of view: the
environment's every control point of each group the game culls (`capture_scene.cpp`), characters and props from the
sun's cascades (out of view to some 55 m, `docs/recon.md` of 2026-11-15), each lamp for 300 s after its last draw
(`lamps.hpp`), the glow lights of every prop in our scene. It lacks the lamps the game has not drawn since the camera
came: the game draws a lamp only while its own bound of it meets the view (`docs/recon.md`, "Lamps that come into
view"), so a lamp's direct light on what is seen is never missing, but the light it puts on what is out of view, which
bounces into the view or shows in a reflection, is missing until the camera has faced it once, after a load and after
every cut. On the deck (9367), 243 of the 245 level lights near the camera that no drawn lamp matched were out of
view; with them the reference rose some 9% (the bake over the reference 3.35x -> 3.08x at the median tile, session 55:
`../tools/measurements/level_lights.py`, `../tools/measurements/augment_lamps.py`, `captures/lights_f9367_all`). The floor puts back the level,
not where the light comes from. Each step found out before it is built:
1. **What it costs a player now (offline).** The deck (9367) and the market (7739), the ferry's level exported
   (`../gamedata/levels`): ours with the capture's drawn lamps against ours with the level's too
   (`augment_lamps.py`'s folder), each against the reference with all of them, per 64 px tile (`--pt-reference`,
   192 frames), and through Ray Reconstruction (`tools/verify_pt_offline.py`): the share of tiles 5% and 10% off and
   which (a reflection of a lit place behind, the bounce off a lit wall out of view). That is the first look after a
   load or a cut.
2. **Where the engine keeps every lamp.** Its scene holds every registered light (the render thread's list) and the
   level holds them as light components (the game thread's objects, their properties found by name at run time, as
   UE4SS reads them). Found from the executable (`../tools/` exe analysis, Ghidra in `Documents\Tools`), reached by a
   search like the Frame Limit's and the Streaming Fix's (`../common/game_code.hpp`), its test in `check_fast` where
   the game is installed. Of each light: position, colour, radius, cone, source size and whether the game lights with
   it now (registered, visible, switched on, its time of day's sublevel loaded), read off the game's threads.
3. **A lamp from it.** The 112 bytes a light draw gives (`lamps::GameUniforms`), computed as the engine computes them;
   a lamp the game draws is still taken from its draw, the engine's list fills in the rest within the kept list's reach.
Checks: (1) item 1's numbers stated before any code, and the fix's target from them. (2) In game at the save's place,
the bar and the ship's hall: every drawn lamp matched by one of the engine's (position within 1 cm, colour within 1%,
radius and cone exact), and over a route no lamp of the engine's list surely in view (`sure_share`) that the game does
not draw (no switched-off lamp taken). (3) The first look: after the game's start at the save's place and after the
cut into the hall, per tile against the same view after a full turn (`tools/tile_ratio.py`): the tiles 10% off at 1 s
no more than the view's after the turn, where without the list they are more (item 1). (4) Nothing on the game's
threads; the reading's CPU time off them stated; our GPU time in the hall within +0.3 ms. (5) Where the search finds
nothing (another version of the game): the drawn lamps alone, as now, and one log line. (6) GBV clean, every other
test as its baseline, `check_fast`.

*Stage 7 item 7, step 1 measured (2026-12-13, session 114): the floor carries the lamps the game has not drawn; the
engine's list not built.* The deck (9367) on `4aea2e9`: its 130 drawn lamps against 448 with the level's undrawn ones
(`captures/lights_f9367_all`), each against the reference with all 448, 192 frames. Without the floor (the reference's
view) the undrawn lamps are 8.1% of our indirect light (diffuse 8.3%, specular 4.6%), the median 64 px tile 8.5%
darker and 40% of the tiles more than 10% darker; with them ours is 1.015 of the reference's whole view, without them
0.933. As installed, the floor, fitted to the game's bake (which has every lamp), puts that back: the environment's
diffuse light over the bake -0.322 / -0.028 / +0.179 with the drawn lamps, -0.317 / -0.030 / +0.165 with all (sums
0.963 and 0.956). Through Ray Reconstruction (`tools/rr_offline.sh`, the whole picture at frame 32 of a still camera)
the drawn lamps' picture over all lamps' is 1.000 for the whole view, 99% of the 456 tiles within 4%, 2 tiles more than
5% darker (0.914 and 0.935, at the view's right edge), none 10%. What a player sees of the lamps the game has not drawn
is a few percent at one edge: items 2-3 (reading the engine's memory off its threads, a search to keep working across
the game's patches) are not built for a gain under the checks' resolution. Reopened if a view shows a tile 10% off
through Ray Reconstruction with the level's lamps against the drawn ones (`../tools/measurements/augment_lamps.py`).

*Found on the way: the deck's light over the reference, and the bounce cache's two causes (session 114).* The deck's
environment diffuse light over the reference (no floor; the 10th, 50th and 90th percentile tile) was past item 5's
marks on `4aea2e9`, unseen because the suite's `pt_reference` is Kalm's, which has no lamps. At 192 frames a run's
tails move by up to 0.05, enough that a bisect named `195d185`, which at 768 frames stands where the builds before it
do. Four runs each at 768 frames: `4a18451` -0.07 / -0.001 to -0.014 / +0.085 to +0.116, `195d185` -0.06 / +0.001 to
+0.012 / +0.089 to +0.129, `4aea2e9` -0.02 to -0.04 / +0.017 to +0.051 / +0.12 to +0.23 (seven runs, the rays a pixel
and the cache's old ways as test bits changing nothing beyond that spread). The bar: +0.013 at the median before,
+0.023 on `4aea2e9`; Kalm as before. Two causes, both in the bounce cache:
- *A cell's light was the light at one point.* The update samples the sun, the lamps and a bounce ray at the cell's
  point, which was the hit of the ray that claimed the cell, kept for the cell's life (up to 4096 frames since
  `195d185`, and with the camera still every cell in view is asked each frame, so never freed). A cell whose point
  lay by a lamp stayed bright, one whose point lay in the shade dark, and which cells got which points was a race:
  the run-to-run spread. Now one ray in 32 of those that ask for a cell makes its hit the cell's point
  (`bounce_cache.hlsli`, `kBouncePointShare`; test bit 64 the way before), so the 32 samples of a cell's running mean
  come from where rays meet it: four runs at 768 frames -0.020 / +0.049 to +0.051 / +0.175 to +0.181. Steady, and
  high: the fixed points' typical cell had been under its mean (a light near a lamp is skewed), so their median sat
  under the level the cells' mean gives. The deck lit by its glow (`pt_glow`'s view, 256 frames) rose the same: -0.088
  / -0.010 / +0.082 before, -0.065 / +0.009 / +0.108 after; with the points fixed (test bit 64) -0.085 / -0.008 /
  +0.084, and with one ray in 8 moving them -0.060 / +0.012 / +0.115: that a point moves matters, how often little.
- *The lamps' light was taken off the surface.* The update and a miss's hop (`probes.hlsl`, BounceUpdate;
  `probes_common.hlsli`, GatherRaySharcFast) took the lamps' and the glow lights' light at the lifted ray start
  (`WallSafeOrigin`: 2 cm and 0.2% of the distance along the normal), that much nearer a lamp over the surface. They
  are now taken at the point, with their shadow rays from the lifted start as before (the `bias` argument every other
  caller already used).
With both, at 768 frames: the deck -0.029 to -0.030 / +0.027 to +0.030 / +0.120 to +0.123 (one ray a pixel -0.046 /
+0.019 / +0.124: the four rays lift the dark tenth, the tail is not theirs), the bar -0.015 / +0.022 / +0.068 (within
the marks, steady), Kalm -0.001 at the median (`pt_reference` passes). At 192 frames the deck -0.041 / +0.027 to +0.028
/ +0.142 over three runs: the suite now has it as `pt_lamps` (`--diffuse-only 0.045 0.16`, the environment's diffuse
light alone: the deck's specular light stands over item 5's marks as recorded there), which the drift (+0.038 / +0.195
at 192 frames) fails. Cost: `PathIndirect` on the deck 6.31 ms against 6.23 at the median of three paired runs (the
build before 6.11-6.34 on its own; one ray in 8 made points at +0.2 ms). What stands: the deck's 90th percentile tile
+0.12, 0.02 over item 5's mark (item 5's own deck 0.01 over).

### Release testing order (2026-12-13, session 126)

Use the launch brief below for the package and acceptance checks. Use this order for renderer work.
The unit of work is a reproducible failure in a shared system. Keep each failing scene as a test.
Before spending another flight on appearance, state what observation would distinguish two causes.

1. **Establish the comparison.** Leave RenoDX, the separate Texture Upscaler and SCSKiller out of
   both arms. Keep the display, game HDR, DLSS and camera settings fixed. Record the capture colour
   space. Re-record the game and PT controls once per setup, then reuse them. Sessions 119–125 used
   all three extras. Session 126 still used SCSKiller. Its recorder was removed without clearing existing
   shader caches. Separate first-run compilation from repeat runs when timing. Qualify the actual zip
   with its own INI in item 6 below.
2. **Stability and missing geometry first.** Use the Kalm and Chapter 12 starts, loading and switching
   lighting modes. Monitor the historical Chapter 12 decode fault during wider testing (session 138).
   Reproducing the old workload is no longer a launch requirement. If the fault recurs, preserve the
   log and reopen it as a blocker. Match a bright frame to its own geometry, fit verdict, skipped light
   draws and fallback, allowing for delayed log lines. Test the same mechanism
   on cuts 16 and 18 and an unrelated transition. Check the river for offscreen misses separately.
   Require repeated clean loads, valid geometry, no GPU faults or full-frame bursts and correct fallback
   when geometry really is absent. A clean run alone cannot clear an intermittent failure.
3. **Prove lighting fixes transfer.** Compare direct, bounced, reflected and emissive light against the
   reference and the game on the same surfaces. Check the cabin, river, Kalm and ship. Use the dark ink,
   jacket, wrist, waterline and cliff gaps as measurements. The broad spotlight classification and 60%
   reflection check are approximations. Revisit them with the new controls. Each fix must explain the
   original failure and survive a second view with different lighting. Avoid scene-specific constants.
4. **Sample what can break differently.** Add a saved start or repeatable route per missing condition.
   Include fast outdoor travel and foliage, combat and effects, a cave or night scene, neon, and a
   different moving set. Exercise PT, hybrid and the return to game lighting. Keep some routes out of
   tuning and run them on the candidate. Track new causes separately from repeats. If a new route
   exposes a new cause, expand coverage around that system. If failures repeat, fix the common path and
   rerun its affected routes. Check every reported issue before launch. No claim of exhaustive coverage.
5. **Qualify the actual zip.** Finish items 3–6 below including other hardware, memory pressure, long
   sessions, clean install, upgrade, disable and removal. Review representative footage and frame times,
   and require the known defects closed and the full validation suite passing. Public steps still wait
   for approval. Estimate remaining work from the rate of new failures on previously unseen routes.

For speed, check a hypothesis in the smallest relevant offline test, screen variants together where possible
and run the full GPU suite on the selected renderer change before committing. Keep the broad playback checks
separate from targeted every-frame checks. A sampled video can miss flashes.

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
   Found (session 113): Insert only leaves the game's AO chain undrawn there, Delete the hybrid sun pass: neither
   changes what is seen, so both unbound by default. Waiting costs (NPC Motion's `RayReconstruction=0`, two runs an
   arm by turns, the save's place): 10.2 ms a frame against 9.1 with the part left out, GPU busy 7.1 against 6.9
   ms, and the capture's 2.3 GB of video memory made at the device's start. So ours start at Ray Reconstruction's
   first evaluation (on a thread of their own, the passes and the capture live from a present after it), and
   nothing of ours runs in the game's command lists before.
   Done (session 113): the start takes 1.1-1.4 s on its thread and comes at the title screen (Ray Reconstruction's
   first evaluation is there, some 20 s before the world); started in play (NPC Motion's key), its first frame took
   203 ms making our reflections and direct light for the view, now made ahead in the start (that frame only sizes
   them, 4 ms). Waiting: 9.45 ms against 9.19, GPU busy and video memory as with the part left out (6.1 GB in use
   on the GPU both, 10.3 with ours running), the rest ReShade's calls into our callbacks, which now return before a
   list's data is looked up. Where Ray Reconstruction cannot run as known at the load (no NVIDIA driver: no
   `nvapi64.dll` in the system folder; NPC Motion's `RayReconstruction=0`, in the combined add-on) none is
   registered: 9.20 ms against 9.20, GPU busy 6.9 both (two runs an arm). Without the game's `nvngx_dlssd.dll` NGX runs the driver's own copy (310.9.0.0,
   the driver store's `ngx-builtins`): not a case of ours.
2. **The DLSS file a player has.** The game ships `nvngx_dlssd.dll` 310.3.0, whose default is preset D; ours was
   judged with NVIDIA's 310.9.16 and preset F (`../NpcMotion/docs/ray-reconstruction.md`). The path-traced mode
   through the game's own file (`..\..\Backups\FF7Rebirth\2026-11-08-before-dlssd-310.9.1`) offline
   (`tools/rr_offline.sh`, `tools/verify_pt_offline.py`), in game only if the two differ; where F is needed, the
   README says how to get it, and NVIDIA's file goes in the zip only as its licence allows.
   Found (session 113, 2026-12-13): the game's NGX takes Ray Reconstruction from the Streamline folder's file alone
   (310.9.16 put in the exe's folder or the DLSS plugin's is not taken; the driver's own newer 310.9.0 neither), so
   a player runs the game's 310.3.0. It has no preset F: asked for F by name (NPC Motion on RTX 40 and newer) it took
   B, the model before DLSS 4, and the picture was black with a band of specks (in game a median 0.003 against 0.09,
   filmed; offline 1% of the level and NaNs). Fixed: NPC Motion asks only for a model the loaded library has
   (`../NpcMotion/src/rr_preset.hpp`, `PresetForLibrary`: F from 310.9, E from 310.3; a library NGX loads at the
   creation is checked after it and the feature made again), so 310.3.0 gets D, and the creation line says why.
   Offline on five scenes (`tools/rr_offline.sh`'s `RR_ALSO`, the same frames through each library) 310.3.0's D
   had 1.3-3.9x F's fireflies (Kalm 794 against 205), 1.5-1.7x its pulsing and up to 2x the metal's jitter, the
   level within 3%; its E more fireflies and jitter than D in four scenes of five; ours again within 2-3% of
   itself. F is needed: the zip carries NVIDIA's 310.9.16 (the SDK release's own file, its licence beside it: the
   licence lets an application with functions of its own ship the SDK's files) as
   `Engine\Plugins\StreamlineSubset\Binaries\ThirdParty\Win64\nvngx_dlssd.dll` in the place of the game's copy,
   which only our add-on uses, the zip laid out from the game's folder (item 6); Steam's file check puts 310.3.0
   back, then D and the log line; the README says so (item 5), and the overlay shows the model in use (item 4).
   On the way: the offline harness had run the driver's 310.9.0 (NGX with the DLSS folder alone), not the game's
   file; `rr_frames` now has the game's two folders, `--dlssd` and `--preset`; 310.9.0 and 310.9.16 agree within
   the runs' spread, so the judgements before stand.
3. **Other PCs.** Only this one has run it (RTX 5070 Ti, 16 GB, a GPU upload heap). Without the heap: the route in
   game with `LampsMemory=1` (build 65's test). Video memory: the capture's budgets come to 1.9 GB (`CopiesMB` 128,
   `WorkMB` 128, `SoupMB` 512, `BlasMB` 1024, `ScratchMB` 128) beside the game's own at 4K; what we hold and the
   game's measured at the save's place, the bar and the deck (DXGI's budget and usage), the need stated in the README;
   below it the budgets smaller or the part left off with a log line.
4. **The log.** `src/addon/addon_passes_lights.cpp` writes a line for each lamp that comes (210 on a route in the play
   notes): the lamps' news in the `LogSeconds` summary instead; Ray Tracing's lines counted on the route and at rest.
   NPC Motion's overlay shows Ray Reconstruction's model and library (D with the game's 310.3.0, and how to get F:
   item 2).
5. **What a player reads.** `README.md` (a player's part first: what it does, what it needs (an RTX card, DLSS in the
   game's settings, ReShade with add-on support, the video memory) and its cost here; installing, F2, the settings
   that matter, the limits a player could meet from stage 7 item 5's Left, switching it off and removing it, the
   DLSS file the zip puts in the game's Streamline folder and what Steam's file check does to it (item 2); the
   developers' part after), `../Combined/README.md`'s row, `../Combined/docs/release-notes.md` for the launch's
   version, and the Nexus page's text and pictures in `../Combined/docs/nexus.md` (the game's lighting against ours at
   the save's place, the bar and the deck, from `../tools/route_ab.py --film` frames mapped to SDR, each labelled).
6. **The zip.** `../package.ps1 Combined` with Ray Tracing's `Load=1` (its `$off` entry gone at the launch), laid out
   from the game's folder with NVIDIA's `nvngx_dlssd.dll` 310.9.16 (`../tools/fetch_dlss_sdk.ps1` fetching it, its
   SHA-256 b49435ae... checked) in the Streamline folder (item 2), NVIDIA's attribution as its licence asks; the
   notices complete for what is compiled in (the bounce cache follows AMD's GI-1.0 and NVIDIA's SHaRC, the lamps'
   reuse Wyman et al.: our own code, or its licence in the notices).
7. **The public steps**, each on the user's OK: the version (0.2.0: the tag `Combined-v0.1.0` is public already),
   the tag, the GitHub release, the Nexus page and its file, the notes on the four pages (2441-2443, 2498) pointing
   to it.
Checks: (1) the contract check passes, the shipped ini's values the code's; in game with NPC Motion's
`RayReconstruction=0` the game's lighting in every frame, one line in ReShade.log, no fault; the frame
time as with the part left out (within the runs' spread), our video memory none; with RR, ours from its
first evaluation's start on, no frame 10 ms over the median at the start. (2) Through the game's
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
