# Chapter 12 candidate check · 2026-12-20

The flight exposed a cut-dependent input problem. The upscaler switches from packed colour to
RGBA16F on individual frames after the foliage and hair pass. Picking the previous frame's format
left RR without its optional colour-before-transparency guide at 23 transitions on each of two flights,
one with each NVIDIA runtime. RR stayed active. The [hair and RR change](../../NpcMotion/docs/ray-reconstruction.md)
writes both formats before blending and selects one at evaluation. It adds about 16 MiB at this input
resolution. It fixes which data reaches RR. We have no controlled image-quality score for those cuts.

On the fixed build, the camera sequence matched on every flight and none reported a mismatched copy.
In 72 complete lighting windows (58,032 frames), the sun, AO and skin passes ran once per
frame. Local shadows handled all 52,916 eligible draws. No work was reported skipped and no stale
geometry was dropped. Separately, between successive RR counter samples, all 55,800 successful evaluations
received a guide (55,690 packed and 110 RGBA16F) with no new fallbacks. These counts include one replay with
screenshots and four unfilmed lighting runs. They exclude the load, partial intervals and RR-only controls.
Menus and loading can still fall back when the game supplies no usable base pass.

**Timing.** Steam build 23447986, RTX 5070 Ti, 3840×2160 HDR, 1920×1080 input, ReShade 6.9.1,
RenoDX at 203/1000 nits, grain and Frame Generation off. The 148-second lighting runs used the release
INI. The controls forced RR on and left the RT component unloaded.
PresentMon started after confirming the temporary slot. No desktop capture ran during timing.
FPS is 1000 divided by mean milliseconds between presents, p99 is in milliseconds.
D and F are the preset requests recorded by the add-on. A change of runtime and preset together
cannot establish the cost of the preset alone.

| NVIDIA runtime | RR request | Lighting | FPS | p99 | Worst (ms) | Intervals over 50 ms |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| 310.9.16 | F | Traced | 80.30 | 18.29 | 96.42 | 1 |
| 310.3.0 | D | Traced | 83.41 | 17.86 | 41.90 | 0 |
| 310.9.16 | F | Game | 103.63 | 12.43 | 37.79 | 0 |
| 310.9.16 | F | Game | 103.20 | 12.44 | 35.90 | 0 |
| 310.9.16 | F | Traced | 79.65 | 18.34 | 46.10 | 0 |
| 310.9.16 | F | Game | 103.23 | 12.38 | 39.07 | 0 |
| 310.9.16 | F | Traced | 80.82 | 18.11 | 41.83 | 0 |

With 310.9.16, traced lighting averaged 80.3 FPS across three runs and game lighting averaged
103.4 FPS with RR still on. One of the 35,623 traced intervals exceeded 50 ms, compared with
none of the 45,878 control intervals. The 96 ms hitch at 110 seconds did not recur in either repeat.
The display interval reached 102.6 ms.
On the 96 ms interval, the lighting log attributed 3.09 ms to callbacks, PresentMon saw 11.35 ms
of GPU time and about 100 ms of GPU latency. These overlap and cannot isolate the producer of the
delay. With screenshots, the fixed run had a 546 ms gap and the previous build had gaps up to
691 ms. Do not mix those runs into the timing sample. Keep the hitch open. If it recurs, take a
separate game-thread trace and check residency and the present queue before changing lighting.

An earlier static Costa del Sol check with the original libraries and the previous candidate used F2
in place. RR stayed on through five alternating samples. With traced lighting the samples were
82.9, 83.1 and 82.6 FPS. With game lighting they were 95.0 and 95.5. No interval exceeded 50 ms
in the 11,667 presents. Treat this as a different scene and a different control.

To repeat the flight, use `ch12_bronco_start.sav`, verify the row in Load Game and leave the scene
uninterrupted. Use the shared analysis Python to run
`tools/check_lighting_session.py --flight <ReShade.log>`. It checks the chapter's cut timing,
both guide formats, the current profile, per-pass coverage and fallback deltas. For a timing control,
check the same cut pattern with `check_cabin.find_shot` and the guide counters separately.
Keep the raw logs, pictures and timings local in `captures/beta-review-20261220`.
