# The look: a game made for path tracing

The user's goal (2026-12-27): "making the game look like it was designed around path tracing / ray tracing". It takes
the place of "One look" ([recon](recon.md)), which kept a third of the artists' baked light under ours.

Their rulings on how (2026-12-28):

- "I'd prefer to make the lighting accurate instead of making stuff artificially bright. That's why we're giving options
  for people to only use ambient occlusion and shadows."
- "If there's a physical reason something should look some way, we should make it look that way. If not, we shouldn't."
  Lamps may be brighter than the game has them. A part of a buggy that should be black stays black.
- "It should be as if it were realistic, not that it should match the exact realistic lighting of what the game's light
  values are set to." A hearth that should be brighter than the game's number for it is made brighter, and so is the
  sun.
- "It's absurd that you're still using the artist's bake." It is used for nothing: not as light, level or limit, and not
  to tell what is indoors.

## The rules

1. **Every light has a source that one could point at.** The sun, the sky, lamps, fires, things that glow, and what
   bounces off the rest. Nothing lies under it.
2. **A source is as strong as it would really look.** The game's lamps end at arm's length, for a bake does their work.
   - A warm point light no larger than a fixture gets up to 32 times its strength, 1,600 cd at the most, and reaches 8
     m. A fire gets four times what a lamp gets, for burning wood is as bright as many bulbs. What it adds comes from a
     source of 45 cm (a fire's 90), so that the wall behind it does not burn out, and on people it is held to 0.8 of
     white.
   - A candle is a candle: a 65th of a lamp's most, for a real one gives one candela and a bulb 65. It is told by a
     flame's colour and a light that ends within 60 cm. (Until 2026-12-29 a candle was a lamp: two of them flooded the
     daylit rocks of Cosmo Canyon's inn with orange.)
   - What shines in the picture and has no lamp of the game's is found there and is one too, with its copies elsewhere.
   - The sky is as bright as a clear one with a few clouds under that sun (`src/atmosphere/sky.hpp`), and a little darker on the
     side away from it. Clouds take most of the sun's light and little of the
     sky's: where the picture shows a sky too bright to be a clear one under that sun, ours is as bright as that
     (`src/atmosphere/shown_sky.cpp`). Without a sun it is what the picture shows, and as long as that has not been seen, it is dark.
3. **Bounced light indoors is what our rays bring, as an eye used to the room sees it** (`PROBE_EYE` in
   `src/indirect/probes.hlsl`). One number for the whole view, 1/8 to 8: it closes as well, never in open country. It goes by how
   bright the view is, by our own rays alone, and it leaves a dim room dimmer than a bright one. It changes within a
   second, and after a cut it is there at once. It raises daylight that has bounced or that falls in from the sky, and
   since 2026-12-29 what lamps, fires and glowing things throw on walls. The sun's own patch on a floor, the sky in the
   window, a lamp and what it lights stay as they are.
4. **Where no light reaches, it is dark.** But light passes wherever the game lets one look through, such as the back of
   a hull that it draws from outside alone: a porthole lets the day in. A crack in the lining does not. The artists'
   lights beside a face that no lamp gives, and their dimmer of the sun on it, are not followed.
5. **Hair shines as strands do.** The game's highlight on dark hair is two to three times a strand's. Ours levels off
   at 12% of white.
6. **The haze and the fog stay the game's.**

All of this goes with path tracing, or with ray tracing's global illumination. Ray-traced shadows and AO alone keep the
game's own light and look.

## What the two rooms had

White is what the camera shows as white, 1 / pre-exposure. A lamp's strength is in candelas (its colour / 10,000).

| | Inn (white 128 nits) | Mine's gate (white 16) |
| --- | --- | --- |
| Lamps | wall lamps 47 cd, the fire 39, a candle 3.9: they end 1.5 to 1.8 m off. A spot of 570 over the table | lanterns 0.7 to 2.4 cd that end at 3 m, and spots of 20 to 175 from the roof on the ground under them |
| Real ones | a 60 W bulb 65 cd, a wood fire 300 to 1,000 | the same |

## It passes when

| Check | Where it stands |
| --- | --- |
| 1. In the inn, the floor before the fire at least 1.5 times the floor 2 m farther on, the wall by a lamp at least twice the wall three lamp sizes away | The wall passes: 6.4 times. The fire lights the floor evenly out to 4 m, as in the redrawn picture, so 1.5 times comes only at 6 m |
| 2. In the open by day, shade against sunlit ground as under a real sky with the sun at that height, clear or clouded | Passes since 2026-12-29 ([how](recon.md#daylight-against-a-real-sky-2026-12-29)): open shade has 0.42, 0.26 and 0.22 of the light in the sun at 15, 30 and 40 degrees, a real clear sky 0.36, 0.21 and 0.18, the skies one sees in eight chapters 1.1 to 1.5 times that sky's light and ours 1.3. It does not turn with the camera: one number for each of those films, and under clouds, where it is what the picture shows, 860 to 917 nits once the sky has been seen (816 to 1,111 before). Before, ours had up to 2.2 times. Until then the check was the picture's mean against the game's, which has the artists' bake in it |
| 3. Indoors and in vehicles nothing is held to the game's level. Black (under 0.25 nits) has a reason that one can name | Passes. The inn 7%, game 2.5%: its far corners. The buggy 18.5%, game 7.6%: its floor and seats under the roof. The aircraft's cabin 18.6%, game 1.7%: far from the portholes. The Mythril Mine in play 0.7%, game 31%: the day through its gate gets as far as the rock |
| 4. No light through what is shut | **Not wholly:** a line of sun along a pipe under the cabin's rear roof, where the gap in the lining is as wide as a small porthole |
| 5. A cut's first frames within 5% of those after them | The saved cut was within 3.4 to 4.3%. The [Chapter 2 inn](lighting-tests.md#first-light-on-the-post-in-kalm) still misses this. Early material sampling removed the broad flash on the post. [First material and sun samples](lighting-tests.md#averaging-the-first-material-samples-in-kalm) brought mean absolute drift on the post to 9.5% and on the floor to 3.4%. The wall reached 11%. No post run held all five frames within 5% |
| 6. Faces: none burnt out without a light that one can name | Recheck on the candidate. The 2026-12-29 tour found 128 faces in nine daytime openings. On 2026-12-30 we corrected the scale in `chapter_tour.py faces`. The decoder gives 80 nits per scRGB unit. Rescaling the old rounded figures by 80/203 gives roughly 102–213 nits facing the sun (game 79–154), 6–43 in shade. The median ratio of 1.03 between modes for a still face is unchanged. Remeasure highlight coverage and detail from fresh captures, including SDR. |
| 7. No frame costs more than 0.5 ms over the build before | **Not met:** 0.4 to 0.6 ms in the inn, 0.4 to 0.8 ms in the ship's hall with its 529 lamps, in either mode: each place that a ray meets now also asks one more lamp. [Distant daylight](lighting-tests.md#sampling-daylight-through-openings) cost another 2.55 ms in the scenery pass on the first frame of an inn shot. The next frame took the same time as before |
| 8. Ray tracing has the look of path tracing | Passes: the inn 14.9 and 14.1 nits in the mean, the mine 40.0 and 39.4, the buggy 24.0 and 24.2, the hall 16.3 and 16.3 |

## Open

- **Chapter 14's helicopter window** passed the [motion checks](../../docs/handoff-20261229.md#chapter-14-helicopter-window-2026-12-29)
  in RT and PT on 2026-12-29. [Bounced light from a partially visible lamp](recon.md#grain-through-the-helicopter-window-2026-12-29)
  caused the grain. The complete fix costs about 2 ms at the window, above the 0.5 ms
  goal. Two left grain on the wall. Try narrowing the area that gets four. Check the brief change on the
  dark wall after the cut to Rufus separately.
- The line of sun in the aircraft's cabin (check 4), and specks of the same light on the fur of Barret's collar.
- Cured on 2026-12-29: Chapter 14's blue helicopter. Its scene has a "sun" of 2 lux that shines from 43 degrees below the
  ground, and our rays found the clear sky of it; such a light is no sun now (`SunInSky`). The body is dark and greenish
  like the game's. The sparks on its metal in the first film were of that film's short waits after a switch: with 90
  presents its 16 pictures of ours have 0 to 5 lone dots, and 14 and 29 in the weave of a tie.
- Cured the same day: the patches of light that came and went in Cosmo Canyon's inn
  ([how](recon.md#light-that-came-and-went-2026-12-29)) and the specks on shaded stone in ray tracing
  ([how](recon.md#two-pixels-one-ray-2026-12-26), "Six apart"). The hair there had once grown some 40% brighter between
  two films a minute apart; in twelve films over two minutes with the cure it stays within 2 to 6%, the view within 0.3%.
- **Fires whose light the game made a point** get a lamp's light, not a fire's: seven of Cosmo Canyon's, the brazier by
  the weapon shop among them (5.6 cd, 1.5 m, a source of 1 cm; `Fire` in `lamp_lift.cpp` wants more than 2). By size they
  cannot be told from 26 lamps of the same colour elsewhere, nor by a flicker: in play the game's flames hold still. By
  day it makes no difference. The white there is 7,200 nits, as under a real sky, and a wood fire's 700 cd put 1% of that
  on a wall a metre off. At night it would. The inn's torches (3 cm) are fires and look right: beside one, Tifa's face
  has 33 nits, 67 at its brightest, in either mode.
- People at a campfire by night: Cosmo Canyon's evening comes later in Chapter 10. The torches in the Cave of the Gi.
- The few oil lamps as orange as a fire, which get a fire's light: the one on the inn's piano, two more in Kalm, five on
  the ship's lower deck.
- Dark hair in full sun looks paler than it should, in the game's play as in ours: its own colour is a middle brown.
- Hair with the light behind it: the game gives it none, a real head has a bright rim there.
- Lamps found in the picture are forgotten with the session. Kept from one to the next, a hall would be lit from the
  first frame on.
