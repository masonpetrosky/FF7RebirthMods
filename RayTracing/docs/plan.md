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
