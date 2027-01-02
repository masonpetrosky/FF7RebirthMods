# Layered hair

How soft edges work since 2026-12-27, how they were judged, and what they cost. The code: `src/soft_edges.hlsl` (the
method, in its head comment), `src/soft_edges.cpp`, `MakeLayersDisassembly` in `src/dxil_patcher.cpp`, `DrawLayers` in
`src/addon.cpp`.

## The problem

The game's hair is cards painted with see-through strands. It keeps a pixel of a card where
`opacity > noise.x * 255/256 + 1/512`, with one noise value a pixel for all cards. Averaged over the noise that is right
layered transparency. But the noise goes with the upscaler's jitter, so in a still scene the same pixels fall out again
and again and DLSS keeps them as grain. In motion the grain mostly averages out: the gain is largest where the camera
rests on a face (cutscenes, conversations, menus).

The fix before this one drew hair solid above an opacity of 0.40 and blended the thinner parts over it. That is no
transparency between the strands, and its edges were heavier than painted.

## The method

- The game draws and lights hair with its own dithering. We change nothing in that.
- Beside each hair draw the same geometry is drawn twice more. Once into four layers: a layer keeps the nearest fragment
  more opaque than 0.02, 0.16, 0.36 or 0.58, with base colour, exact opacity, normal, the draw's ID and depth. And once
  for what the game's own draw left visible.
- The four layers are the samples of 4x multisampled targets, with all samples placed at the pixel's centre
  (`SetSamplePositions`). The pixel shader runs once and its `SV_Coverage` says which layers the fragment is opaque
  enough for. Depth state changes, clears and draws of these targets all need the same sample positions set.
- After fog, `Light` takes the light of every visible hair pixel (its colour over its base colour) and `Resolve` puts
  each pixel together front to back: each layer's exact share, lit as the 5x5 pixels round it are that show the same draw
  at that depth and lie. What is behind the hair comes from the pixel itself or from neighbours that show no hair.
- The light is a running mean over about four frames (`g_history`), and so is what lies behind the hair and how often it
  is seen. Two surfaces a pixel are kept with their depths and followed along the game's own motion (the G-buffer pass's
  seventh target). A kept light counts for a surface at the same depth: within 0.001 of it where the hair stands still,
  up to 0.006 where it moves.
- A strand is shown with the mean of its light and of that kept round it ([why](#sunlight-on-moving-hair-2026-12-27)).
- A strand whose light is hardly known (`kKnownWell`) is lit as the other strands at its pixel are.
- `Finish` runs once the game has drawn what is see-through (glass, smoke). The game draws that after the fog, straight
  into the lit scene and tested against its depth, so a window tints the room between the strands only where the game
  left the room visible. There `Resolve` leaves the scene alone and keeps the hair's part and the share that shows;
  `Finish` adds them up. Where the game shows hair, `Finish` changes what lies behind it as the see-through things
  changed the pixels round it that show it: as a tint where they darken, added where they brighten. What was drawn
  before the hair (smoke) is told from the hair pixels and stays whole.
- Its moment is the barrier that takes the scene colour out of the render-target state. Nothing can read the colour
  before that, so nobody sees a blend that is half done. In six RenderDoc captures it comes once, after the last
  see-through draw; in one (12266) half-resolution smoke is laid over the whole picture afterwards, which is right as it
  is.

## How it is judged

With the pose frozen (`tools/game_clock.py`), ten plain opacity cuts from 0.05 to 0.95 go through DLSS one after another.
Their mean in linear light is layered transparency without grain.

**Which cuts count.** The mean of all ten is too thin. Yuffie's hair is painted 80 to 85% opaque nearly everywhere: the
mean lets a fifth of the wall through and draws a pale halo, where the game shows solid hair. Pixel by pixel, the cuts
that show hair against the density the game's picture has there, in six captures (bright and dark hair, the game's
lighting, ray tracing and path tracing):

| Painted opacity | 0.1 | 0.2 | 0.3 | 0.4 | 0.5 | 0.6 | 0.7 | 0.8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Shown by the game | 0.13 | 0.24 | 0.38 | 0.51 | 0.64 | 0.75 | 0.88 | 1.00 |

That is the opacity over 0.78, solid from there on. Why is not known (the noise's range or what DLSS makes of rare
pixels). The reference is the mean of the cuts up to 0.78, and `Resolve` divides by the same number (`g_solid`).

The score is the mean difference from the reference over the hair, in PQ x 10,000. The second pair of numbers leaves out
differences in brightness over broad areas (the game lights dithered hair a little differently from cut hair, and that
light is the game's to choose).

| View (4K, DLSS Performance) | The game | Soft edges | Without the level: the game | Soft edges |
| --- | --- | --- | --- | --- |
| Cloud's face, the game's lighting | 172 | 94 | 157 | 76 |
| Tifa before a bright wall | 371 | 140 | 293 | 117 |
| Yuffie before a bright wall | 247 | 170 | 206 | 155 |
| Cloud's face, path tracing | 173 | 125 | 144 | 73 |

Ray tracing was scored with an earlier version (five layers, all ten cuts as the reference): 159 for the game, 84 for
soft edges. In Cloud's close-up the finest detail is 98.5% of the reference's (the game's grain: 114%). Under path
tracing the flicker from frame to frame is about half the game's.

## Flicker

The first version flickered more than the game's own hair (the user, 2026-12-27: "quite a bit of flickering in some
scenes/camera angles"). The light came from the few pixels the noise showed in that one frame. Spread over 5x5 pixels,
the game's fine grain became blots as wide as a lock, and a bright room behind dark hair flashed up round the one pixel
in hundreds that showed it.

Measured with the game's clock frozen (`tools/game_clock.py`): the jump between frames that is no steady motion, after a
blur of 3 pixels at 4K, in PQ x 10,000, and the number of spots that flash. Each number is from two runs by turns.

| View | The game | First version | Now |
| --- | --- | --- | --- |
| Cloud in the sun on the inn's balcony, close | 1.15, 0 spots | 1.8, 7 to 11 spots | 0.9, 2 spots |
| Cloud on the dark stairs of the inn, close | 0.7, 0 spots | 1.2 to 1.4, 6 spots | 1.0, 2 spots |
| Cloud in the room, from behind | 1.05 | not in this run | 1.1 |
| Cloud's face, path tracing | 0.9 | 0.7 | 0.6 |

The worst flash in the sun went from 94 to 16 (the game: 7), on the stairs from up to 155 to 12 (the game: 8). On the
dark stairs the hair still flickers a little more than the game's.

The false light was easier to see than its flicker: sunlit dashes all over the shaded side of the hair. A strand whose
light nobody knows took that of its wider surroundings. Now it takes the light of the other strands at its pixel.

Turning the camera leaves no trails behind the hair.


RTX 5070 Ti, 4K with DLSS Performance (1920x1080 inside), frames with soft edges against frames without:

| View | GPU time a frame |
| --- | --- |
| Cloud in a room in Kalm | 0.21 ms |
| Cloud's face filling the picture's height | 0.28 ms |
| All seven of the party on screen (16 hair draws) | 0.58 ms |
| Kalm's square: eleven people close by, watching the dancers | 0.53 ms |
| Kalm's square, from the fruit stall to the arch: about twenty people, most of them far off | 0.74 ms |
| Kalm's square: the audience close by and the square behind it, about thirty people | 0.95 ms |

The time from frame to frame grows a little less: by 0.53, 0.52 and 0.83 ms in the three views of the square, which is
118 to 111, 102 to 97 and 97 to 90 frames a second (the clock frozen, soft edges on and off by turns). The number of
heads decides it more than their size: small heads far away cost nearly as much as close ones.

Each step for the seven, 2026-12-27: five layers drawn one by one 1.16 ms, five in one draw (eight samples) 0.76 ms,
four in one draw 0.58 ms. The fifth layer was worth 3% of the score, for twice the memory. The light kept from frame to
frame added 0.01 to 0.03 ms in two views of a room. The targets take 56 bytes a pixel of the render resolution, the
light levels about 12, what is kept 64 and what `Finish` needs 16: 300 MB at 1920x1080, 1.2 GB at 3840x2160.
`Finish` takes 0.03 to 0.12 ms at 1920x1080 and 0.1 to 0.45 ms at 3840x2160 (`softedges_test --time`: a small head to one
as high as the picture); it is not in the table above.

Not measured: this version's cost with our lighting on.

**In a playing cutscene** (2026-12-27, the Chapter 12 flight, 32 frames in a row from each camera cut, the game's lighting,
DLSS Performance; motion taken out along the optical flow; one film each, so a tenth either way is no difference).
Jump: how far a frame stands from the two beside it, PQ x 10,000. Flashes: per 100,000 pixels of hair in a frame.

| Head | Jump, first 8 frames: ours / the game's | From the 12th | Flashes |
|---|---|---|---|
| Aerith, close | 9.4 / 13.5 | 6.4 / 8.2 | 15 / 27 |
| Cloud, close | 5.5 / 7.6 | 4.4 / 4.5 | 7.4 / 8.0 |
| Tifa, before the window | 4.8 / 5.4 | 2.2 / 1.7 | 0.9 / 0 |
| Tifa, out of focus | 1.5 / 1.5 | 2.3 / 2.2 | 1.2 / 2.6 |
| Cid, from the front | 4.1 / 3.8 | 8.1 / 8.0 | 8.3 / 8.5 |

**Before glass** (Tifa's fringe before the plane's window, shot 19 with the clock frozen, 26 frames each; the game's own
mean picture is the measure). Until `Finish` the rim was brighter than the window itself, because what showed between
the strands was the outdoors without the glass's tint:

| Where `Finish` changes the picture by | Pixels | Brightness against the game's, before | After |
|---|---|---|---|
| 10 to 30% | 1,146 | 1.15 | 0.96 |
| 30 to 100% | 933 | 1.58 | 1.00 |
| more | 2,510 | 5.97 | 1.78 |

The last row is thin hair before a bright window. Where 72% of a pixel is hair, ours shows 28% of the window; the game's
picture shows less, because the upscaler drops single bright pixels between dark ones. It flickers no more than before
(0.011 of its brightness from frame to frame; the game's 0.017). `SoftEdgesLater=0` in a development session gives the
old picture.

The other heads are as steady as in the table above, filmed once more in the playing cutscene: jump from the 12th frame
Aerith 6.4, Cloud 4.4, Tifa 2.1 before the window and 2.8 out of focus, Cid 6.3.

## Sunlight on moving hair (2026-12-27)

The user: the back of Cloud's hair "looks kind of pixelly" in the view `costa_promenade.sav` opens on, in low sun. The
opacity was smooth; the crumbs were in the light (`SoftEdgesView=2`): dark specks inside a sunlit patch and a jagged
border to the shade, a render pixel wide. With the clock frozen most of them average out, so they are judged live.

**Cause 1: crumbs.** Light was hardly kept on a head that moves a little: worth 3 to 7 pixels' light where the cap is 24.
A strand's place in the pixel, and so its depth, changes with every jittered frame, and the match within 0.001 of the
depth fails. *Cure:* a strand is shown with the mean of its own light (weight 2) and of the light kept round it (3x3
pixels, about 0.004 of the depth, `kRound*` in `soft_edges.hlsl`). What is *kept* stays as it was: a looser match of the
kept light clears the specks as well, but mixes strands anew in every frame, and the light spreads.

**Cause 2: squares.** The kept light was fetched along the game's motion, which leaves out the camera's jitter. So it kept
to the render pixels instead of the hair, and DLSS, which goes by the jitter, drew each of them as a square of 2x2 screen
pixels. *Cure:* the jitter of the frame before less this frame's is added (`g_jitter_back`). It is read from the fog draw's
own View buffer (`View_TemporalAAJitter`), the draw the blend follows on the same command list: a View read at another
draw may be the next frame's. The log's "light kept along the hair's motion" line says in how many blends it was known, and
why not. `SoftEdgesJitter=0` (development) leaves it out.

A private build wrote all that `Resolve` reads for 64 frames in a row, three times, and versions were compared on the same
frames (specks: a pixel against the median of the 3x3 round it, 1000 = white; the game's hair 78 to 87):

| Version | Specks | Light off the game's |
|---|---|---|
| Before | 32, 33 | -3, -5 |
| Light from farther off (spread 2, normal power 4) | 29, 29 | -6, -8 |
| Kept light matched within 0.003 | 21, 21 | -10, -13 |
| With the jitter alone | 27, 28 | |
| **With the jitter, shown with the light round it** | 22, 23 | -4, -7 |
| All light smoothed (what is left is painted detail) | 18 to 22 | |

In the game, one frozen pose, 16 frames each. Grid: the steps between render pixels against the steps inside them, down and
across, 1 = none; the wall behind him 1.05 to 1.12.

| Version | Grid | Specks | Fine contrast |
|---|---|---|---|
| Before | 1.33, 1.26 | 76 | 1 |
| **Now** | 1.15, 1.04 | 65 | 0.91 |
| The jitter's vertical sign turned round (a check) | 1.38, 1.06 | 68 | 0.92 |

The price: 9% less fine contrast in the hair (some of it was specks and squares), and a change of the light shows a frame
later. All passes at 1920x1080 inside: hair over 30% of the height 0.19 ms, a close-up over 90% 0.73 to 0.84 ms (at
3840x2160 inside 3.05 to 3.45 ms).

Single dark pixels that stay in place are mostly the shaded undersides of strands seen through a gap; the game has them.

## Sparks before ray-traced light (2026-12-29)

The user, in Cosmo Canyon's inn with the lighting on: "Tifa's hair. There are little flashes around the edges." Points on
the outline jumped to 300 to 750 nits before a wall of 10 to 55 and faded over some ten frames.

**Cause:** `Resolve`, not the lighting. Ray-traced light is noise until Ray Reconstruction has cleaned it: a wall is dark
but for single pixels a hundred times as bright. What lies behind the hair was the mean of 5x5 such pixels, kept for some
eight frames. So each bright one became a round spot that stayed: no noise any more, but a light, and Ray Reconstruction
kept it. (Seen in its input, guide view 7. With `SoftEdges=0` the sparks are gone.)

**Cure** (`g_noise`, on while Ray Reconstruction asks for the colour before the hair; the picture without it is what it
was): what lies behind is split. Up to twice its usual light (the square of the mean root, which one pixel of many hardly
moves) it is averaged as before. What is over that goes on raw, to single pixels: one of the 5x5, drawn at random, as
often as the hair lets it through and never oftener than the wall is seen round the pixel.

Frozen, 60 frames at 4K, sparks over 8 nits and over 100, path tracing and ray tracing:

| Version | Path tracing | Ray tracing |
|---|---|---|
| Before | 33, 6 | 35, 7 |
| **Now** (path tracing twice) | 16 and 7, 0 | 20, 0 |
| The game's hair | 1, 0 | |

In play, over 100 nits: 0.06 a frame, before 0.57. Strands over skin are as smooth as before, and the light where hair is
thin is the same (1.06 times the game's, before 1.05). Costa del Sol in full sun: no sparks before or now. It takes
0.01 ms, at most 0.10 ms (thin hair over 90% of the height at 1920x1080 inside).

Tried and left: everything raw (7 to 10 sparks, but grain on strands over skin); no mean over frames (13 sparks); raw light
without the last limit (3 over 100 nits: one bright pixel seen deep in the hair went to all round it, a spot again).
`softedges_test` has the case ("noise behind thin hair"): the right light within 4%, and no spot that stays.

## Keeping light with frame generation (2026-12-30)

Motion points to the previous rendered frame. The main depth clear starts
the next one. If another clear comes before a blend, or soft edges were
off for a frame, discard the old light. Where no main depth clear comes
at all, allow at most twelve presents between blends. Frame generation
can show six pictures per render on a separate queue, with two bursts
straddling the recording of a frame. The old limit of four discarded
light even on consecutive renders.

For a check, run the Chapter 14 opening in PT at 6×. Use the development
`ReloadKey` with unchanged settings five seconds after the three-lamp
cut, then again after the helicopter capture and four seconds later.
Read the last two soft edge summaries. In `captures/heli-1230/pt-hair6`
only 4 of 194 and 2 of 163 blends with motion used history. In
`pt-haffix6` all 193 and 162 did. Every blend had jitter and motion
in both runs. These counts measure history availability. The shader
still rejects individual samples by depth and motion.

`softedges_test` checks the actual light on a card. After a change from
2 to 1 it measured 1.937 at one, five, six and twelve presents (expected
1.941), and 0.998 after a skipped blend, a disabled frame or thirteen
presents (expected 1). Previously five and six gave 0.998 and the skipped
blend gave 1.937.

## Opaque surfaces

The game's dither shaders also draw [solid cabin panels](../../RayTracing/docs/recon.md#opaque-cabin-surfaces).
When the scene contains ray noise, Resolve leaves the original pixel
for Ray Reconstruction if the first layer has full opacity throughout
its 3×3 neighbourhood and its draw ID matches the fully opaque visible
surface at the centre. Check the stored opacity before scaling. At that
point the pre-blend snapshot is already written, the kept depth is zero
and Finish has no work for this pixel. Debug views still show the layers.

In `softedges_test`, a solid card lit at 2 suddenly changes to 1 on one
side and 3 on the other. The adjacent pixels used to give 1.973 and
2.020. With noise enabled they give 0.999 and 2.998. Opacity 254/255
still blends over time (1.937 on a uniform change from 2 to 1).

## Traps

- "Behind" must never be hair of the same lock a hair deeper: beads of grain at the tips. Only pixels that show no hair
  count.
- A hard rule that drops hair hidden behind a face draws a skin-coloured line beside it. Neighbours vote instead.
- Scene depth has to be the exact one. Half precision mixes up strands that lie close together.
- NVIDIA's driver 32.0.16.2147 leaves old depth behind when only some rectangles of the layers' depth buffer are cleared
  (`softedges_test` found it). The add-on clears all of it.
- Barriers are recorded on other threads, ahead of the blend. The motion target's "render target" state seen at the blend
  is the next frame's: taken for this one's, it dropped the kept light in one frame of eight, and in some places in all.
  `ReloadKey` logs how many blends used what was kept: look there before believing a comparison.
- A setting for the kept light that is perfect with the clock frozen can fail in motion: within 0.001 of the depth, 8 to
  56% of a moving head's hair kept its light; with the tolerance that grows with the motion, 84 to 99%.
- Fine detail measured as contrast also counts false specks of light. Look at the picture before keeping it.
- The kept depths need 32 bits. Rounded to 16 they lost a fifth of the kept light.
- Compare flicker by turns, each version twice: something behind the hair can start to flash between two runs.
- A few faint flecks of the ribbon's colour are left in Aerith's hair.

## Chapter 12 cabin, PT Performance (2026-12-30)

The first 24 presents of shots 14–26 show a burst of mottling after camera cuts.
Cloud's hair still looks grainy after 200 ms. To reproduce, run the following from
the root with the analysis Python and the lighting build. Each recording replays
the flight from the save in a fresh session.

```powershell
$film = @('--addon', 'build/CombinedLighting/FF7RebirthMods.addon64', '--frames', '24', '--box', '1160,190,3360,1140', '--ini', 'CheckImage=0')
python tools/cut_film.py record captures/base pt @film
python tools/cut_film.py record captures/wider pt @film VegetationAndHairFix/SoftEdgesTune=1.6,0.005,6,0.78,24
python tools/cut_film.py hair captures/base,captures/wider
```

Median fine contrast (PQ × 1000) in the first 95 ms and available frames from 190–320 ms.
The original baseline used a larger crop containing the same native pixels.

| Patch | Base early | Wider early | Base later | Wider later |
| --- | ---: | ---: | ---: | ---: |
| 14 rear hair | 2.94 | 2.48 | 1.77 | 1.26 |
| 14 seat | 7.13 | 7.16 | 6.92 | 6.97 |
| 15 Cid | 14.86 | 9.19 | 2.95 | 2.79 |
| 17 Cloud | 10.62 | 3.23 | 8.25 | 3.86 |
| 25 Aerith left | 22.17 | 9.11 | 4.84 | 3.66 |
| 25 skin | 0.64 | 0.59 | 0.29 | 0.32 |
| 26 Aerith wide | 5.37 | 5.25 | 4.85 | 4.83 |

Wider irradiance weights reduce speckling but soften Cloud's strands. Keep the defaults.
These are spatial measurements from one flight per setting. Generated frames can repeat.
The eight-ray diagnostic still showed speckles and stalled across several time bins.
The partial soft-edges-off run also changed the threshold, so it cannot isolate the cause.
Next compare the same coverage with a wider filter only while lighting history is short.
Check moving hair and silhouettes once history fills, including a repeat baseline.

## Sunlight at gameplay distance (2026-12-31)

The light between spikes on the back of Cloud's head in Corel looked almost as bright as the
sunlit tips. A nearby NPC had the same problem at the crown. Removing just the sun's specular
lobe took the median brightness from 155 to 152 nits on Cloud and from 114 to 110 on the NPC.
It took Tifa from 81 to 58. Changing the highlight for everyone would miss most of the problem.

In RenderDoc frame 15965 the two visible patches of Cloud's hair beside the sword have median
device depth 0.01293 together. With reverse Z and the game's 10 cm near plane this is 7.7 m.
The old relative depth tolerance of 0.004 gave light from a strand **31 mm away** a weight
of 1/e in the final 3×3 average. At portrait distance it travelled only a few millimetres.
Eight fixed opacity cuts in play showed distinct shadows between locks that were missing in the blend.

`HistoryScale` keeps the portrait settings out to 2.4 m. Farther out, the depth tolerances
for reusing light at this pixel and around it stay near 2.4 and 9.6 mm respectively, until
9.6 m. Beyond that, a quarter of the original relative tolerance remains for distant heads.
The same scale reduces the maximum weight of old light and the influence of neighbouring
strands. The allowance for motion, this frame's 5×5 samples, the coverage, and the lighting
model stay as they were. In `softedges_test` a second lock at 8 m, 32 mm behind the first,
received 1.508 for a target of 1. It now receives 1.024. At unchanged depth the same sudden
change of illumination is still smoothed, from 2 to 1.731 on the first frame.

### Held views

4K HDR10, DLSS Performance, path tracing and Ray Reconstruction. Each line compares the earlier
shader and the new shader in the same held pose. Error is the mean absolute PQ difference
from the eight-cut reference, times 10,000, after subtracting the difference blurred with a
12-pixel Gaussian. Lock contrast is the RMS difference between Gaussian blurs at 1.1 and
4 pixels, divided by the reference's. The closer to 1 the better. Noise can raise it too.

| View | Error before | Error now | Lock contrast before | Lock contrast now |
| --- | ---: | ---: | ---: | ---: |
| Corel, Cloud from behind | 272 | 186 | 0.53 | 0.79 |
| Corel, Cloud from the front | 143 | 100 | 0.68 | 0.85 |
| Corel, NPC in white | 183 | 124 | 0.72 | 0.84 |
| Corel, Tifa | 75 | 67 | 0.96 | 0.97 |
| Costa del Sol, Cloud from behind | 192 | 150 | 0.74 | 0.90 |
| Costa del Sol, seated NPC | 113 | 89 | 0.69 | 0.81 |

The Corel repeats after reloading the new shader were within two points of the first new result.
Ray tracing in the rear view went from 3.81 to 5.65 in lock contrast on the 8-bit PQ scale,
close to path tracing's 3.77 to 5.64. The table uses the path-traced reference only.

A second visit with the extracted 0.1.6 preview caught Cloud with his arm raised
and head turned in direct sunlight. Detail error dropped from 183 to 152 over the
side of his head and from 133 to 107 over the fringe in the next view. The crown
of the NPC in white went from 184 to 125 and Tifa's hair from 82 to 73. The
fringe selection excludes another head behind Cloud. The NPC selection ends
above the shirt. The opacity samples and both shader versions share each pose.

**Tradeoff in motion.** In Costa's low sun, on a 60×46 patch inside Cloud's hair while he
turned his head at idle, the median change in fine detail after motion compensation rose
from 0.11–0.12 to 0.17–0.18 in 8-bit PQ codes. Detail increased too. Relative to the detail
present, the change was about 8–9% before and 10% now. The two head angles came from
separate stretches of animation. The most aggressive setting reached 0.26 and brought back
speckles. Check normal play alongside the held scores.

### Repeating the test

The local sessions are `locks-corel-05` and `locks-costa-02` under `captures`. In Corel, use
the Chapter 7 pickup save, heading −65°, pitch −14°, then 175° and −6° for the front. In Costa,
use the opening view of the promenade save. Freeze the game clock after the view settles.
For each hold record full-resolution HDR crops at the same cadence. With soft edges and
dither strength off, step the character threshold from 0.05 to 0.75 by 0.10. Allow the new
settings and exposure to settle between clips. Keep the last 12 or more frames per cut.
Record a repeat with soft edges back on. For Corel, `SoftEdgesView=1` supplied an opacity mask.
Use white inside the hair and leave a three-pixel margin at its edge. Costa used a diagnostic
mark on shading model 7. The local `boxes.json` and `lab.json` record regions and steps.

```powershell
python tools/measurements/hair_detail.py captures/locks-corel-05 stockpt buildpt newpt --box 1840,921,1994,1065 --mask captures/locks-corel-05/Cloud-mask.png
python tools/tests/test_hair_detail.py
```

The scorer takes up to 14 final frames per clip and gives each opacity cut equal weight in
linear light. Check the pose and lighting by eye. A matching clock and no camera cuts cannot
guarantee matching exposure or a still pose.

## Light between pixels in 0.0.13

The shader used to round a strand's previous position to the nearest
pixel and center a 3×3 Gaussian there. A small camera jitter could
replace a whole column of light. In `CheckKeptLight`, put a dark
half and a bright half on one card, keep their light for 12 frames,
then draw it under even light. At offsets of 0.499 and 0.501 pixels
the same pixel read 1.773 and 2.222. The target is 2 on both sides.

`Resolve` now centers the final 3×3 average on the projected strand.
A quadratic B-spline gives zero weight to each tap as it leaves the
window. Each axis sums to one before the depth, confidence and screen
edge checks. Scaling by (1 + 2 exp(−½))² keeps the old total weight
relative to the strand's own light. This changes the light shown now.
The history written for the next frame, opacity cuts, depth limits,
lighting model and handling of opaque patches stay the same.

The new readings were 1.996 and 1.998. The 8 m test still gave 1.024
on a lock behind the first and 1.731 on the same lock. The D3D12
validation run passed the glass, resize, frame gap and random tests.

### Gameplay comparisons

At Corel's Seaside Inn, use the same eight opacity cuts and mask as
in [the sunlight test](#sunlight-at-gameplay-distance-2026-12-31).
The first comparison used a live shader replacement during one held
pose. The two old readings bracket the trial.

| Area | Old detail error | New | Old flicker | New |
| --- | ---: | ---: | ---: | ---: |
| Cloud | 123.57 / 122.99 | 121.53 | 2.51 / 2.46 | 2.71 |
| Clerk's crown | 121.26 / 120.62 | 116.64 | 1.02 / 1.31 | 1.23 |
| Tifa | 49.11 / 47.89 | 48.57 | 1.15 / 1.18 | 1.30 |

The small improvement in Cloud's detail came with a higher change
between frames in that pose. Check the side view too. At heading
−144°, pitch −10°, record 60 consecutive frames each in old, new,
new, old order. The mean absolute high-frequency contrast rose about
2% on the tips and 1.5% on Aerith's hair. Average consecutive changes
stayed within 0.002 on a 0–255 PQ scale on both heads. This test
holds animation still. It measures jitter and reconstruction noise.

The second Costa run used the exact shader from the preview, then
the old shader from the previous source, in one process. In a fixed
pose under the palms the old, new, new, old sequence gave mean detail
errors of 135.92 → 133.89 for Cloud and 90.49 → 88.21 for the reader.
Flicker averaged 1.92 → 2.05 and 1.05 → 1.06 respectively. This
version fixes a specific jump at half a pixel. A general reduction
in shimmer is still unproven. The twelve 101-frame idle films split
unevenly between turns of Cloud's head into the sun and into shadow.

Six skin and clothing samples in the side view in Corel, on Cloud's
cheek, arm and collar and Aerith's cheek, sleeve and skirt, changed
by at most 0.23% in mean luminance. Compare the last 14 frames of each
take on the same patches. Check the eyes, lashes and teeth separately
at portrait distance.

### Time on the GPU

Run `softedges_test --time` in old, new, new, old order. These are
medians in milliseconds on the synthetic 3840×2160 cards with history
enabled, including the later blend. They exclude the rest of the game.

| Card height | Old | New |
| --- | ---: | ---: |
| 3% | 0.436 / 0.439 | 0.433 / 0.434 |
| 30% | 0.706 / 0.712 | 0.709 / 0.714 |
| 90% | 2.989 / 2.986 | 2.984 / 2.992 |

## Sharing reads in the hair pass (2026-12-31)

An 8×8 group in `Resolve` now reads one 12×12 rectangle including the two pixels
around each edge. The same 5×5 searches for light, visible layers and the room
behind the hair reuse these values. Keep the full depth here. Using the half
precision depth in the lighting texture can join nearby strands. Groups with no
work skip the read. At the edge of the picture even the threads outside it must
help fill the rectangle before they leave.

The GPU test puts a single strand in the last pixel of a 65×49 image. Its only
source of light lies across both group boundaries. It passed with a maximum
error of 0.0010. In a separate check, the old and new shaders returned identical
bytes across 22,869,312 bytes of test images, excluding row padding.

Two instrumented 4K PT flights on the RTX 5070 Ti measured the following mean
GPU times in milliseconds for `Resolve` alone. Each flight sampled one frame in
four. We excluded frames that also timed individual draws. Each version ran once.

| Flight seconds | 0.1.6 | 0.1.7 |
| --- | ---: | ---: |
| 3–146, entire test | 0.407 | 0.331 |
| 66–85, cabin | 0.942 | 0.734 |
| 85–91, close views | 1.077 | 0.840 |
| 115–145, outside | 0.093 | 0.089 |

The 95th percentile in the close views fell from 1.337 to 1.035 ms. Mean GPU
busy time across each flight rounded to 19.87 ms in both runs. Use the regular
unfilmed flights to judge frame rate. The timing queries stay in the local test build.

The ZIP replay in Corel (`locks-corel-07`) used another idle pose. Against that
pose's eight opacity cuts, detail error fell from 130 to 101 on Cloud from the
front, 158 to 138 behind the sword, 179 to 122 on the nearby NPC's crown, and
71 to 65 on Tifa. The comparison starts with the shader from before the
sunlight fix. Reloading the 0.1.6 shader into the same shot gave 102, 137, 122
and 65 respectively. This check isolates the cost change from the earlier
improvement in strand detail. The slight increase in flicker remains.
