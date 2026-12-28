# The look: a game made for path tracing

The user's goal (2026-12-27): "making the game look like it was designed around path tracing / ray tracing". It takes
the place of "One look" ([recon](recon.md)), which kept a third of the artists' baked light under ours. The artists'
picture is the brief for the mood and the level of a place, and no longer for where light falls.

Two redrawn stills are the targets: Kalm's inn in the morning and the Mythril Mine's gate (`private/mockups/
path-tracing-look/`, on this PC only: `inn-target-4k.png`, `mine-target-4k.png`, the brief they passed beside them).

Built on 2026-12-28 on saved frames, in the lighting's own build ("A room made for our light" in [recon](recon.md) says
how and what was tried). The game has not run with it.

## What the two rooms had

White is what the camera shows as white, 1 / pre-exposure. A lamp's strength is in candelas (its colour / 10,000).

| | Inn (white 128 nits) | Mine's gate (white 16) |
| --- | --- | --- |
| Lamps | wall lamps 47 cd, the fire 39, a candle 3.9: they end 1.5 to 1.8 m off. A spot of 570 over the table | lanterns 0.7 to 2.4 cd that end at 3 m, and spots of 20 to 175 from the roof on the ground under them |
| Real ones | a 60 W bulb 65 cd, a wood fire 300 to 1,000 | the same |
| Daylight | on the floor by the windows 15 nits by our rays, 78 by the bake; on the far wall 0.5 and 33 | the gate alone, about as bright as the bake |
| Picture's mean, ours over the game's, without the artists' light | 0.55 | 1.00 |

## The rules

1. **The artists' baked light is a net.** A room whose own lamps, fires, windows and glowing things bring it less than half
   of what the artists gave it gets the missing part from their bake, shaded by our rays. A room with its lamps on has
   none of it, and its dark corners stay dark. Where the artists dim their light for a shot, as in Chapter 12's flying
   cabin, nobody has less than half of what they leave. Beside that the bake has one more job: to hold back daylight that
   comes in through holes in our scene. (As first written, none of their light was to be left. But some rooms are lit by
   nothing that stands in them, and those went black.)
2. **Daylight in a room is raised where it is shown,** all of it on one side of a surface by one factor: 6 at the most,
   until it and the room's other light are 1.2 times the bake's level. Near a window a room is as bright as the artists
   had it. Farther in the light falls off as our rays find it. Never on the way from wall to wall, so nothing feeds on
   itself.
3. **A lamp is as strong as the camera makes it look.** A warm point light no larger than a fixture (25 cm), whose own
   light ends within 3 to 5 m, gets up to 16 times its strength, but no more than 800 cd and 6 cd for each nit of white.
   A fire gets four times what a lamp gets: burning wood is as bright as many bulbs, and the artists gave the inn's
   hearth less than its wall lamps. The light reaches as far as it counts, 8 m at the most. Things that glow light a room
   as well, 8 times as strongly as they shine at the most. Nothing is weaker than the game has it. Studio lights, fill
   lights and spots stay as they are.
4. **A source is never much brighter than white.** What rule 3 adds comes from a source of 45 cm, a fire's from one of
   90, so that the wall right behind a lamp and the back of a fireplace do not burn out. Nor does anybody beside one: on
   people it is held to what brings a surface that faces the lamp 0.8 of white, by its strongest colour. The room round
   them has all of it.
5. **The haze and the fog stay the game's.** No new lamps, no added glow.

## It passes when

| Check | Where it stands |
| --- | --- |
| 1. The two rooms against the targets (linear, % of white): the floor by the windows at least 0.8 of the game's, the wall by a lamp at least twice the wall three lamp sizes away, the floor before the fire at least 1.5 times the floor 2 m farther on | The inn passes: the floor by the windows has 0.97 to 1.15 of the game's light, the wall by a lamp 4.3 times that of the wall 80 cm farther down (the lampshade is 27 cm wide), the floor 1.5 m from the fire 2.4 times that of the floor at 3.5 m. The mine's gate was not saved, so it waits for the game |
| 2. The picture's mean 0.75 to 1.35 times the game's in those two, in the ship's hall and in each chapter's opening | The inn 1.28 toward the door and 1.33 from the still's camera (redrawn 1.31), the hall 1.01, the cabin 1.08. The rest in the game |
| 3. No more pure black (under 1% of white) than the game's picture has plus 3% of it | The inn passes: 5.6% of the picture, the game 5.3%. **The hall does not:** 12.5% and 5.3% (33.2% before) |
| 4. In the open by day nothing changes: the street, the beach and the river within 3% of the build before | The street is the same to 0.1%. The others in the game |
| 5. A camera cut's first frame is as bright as those after it (5%), and a lamp does not pulse while the camera's exposure moves | **Not quite:** the inn's first frame is 7% under those after it, much as before (7.5%). The rest in the game |
| 6. Faces: none burnt out that the game does not have burnt out, the skin's median 0.7 to 1.5 times the game's | The inn 1.36, the street 0.96, the cabin 0.97. With a fire like the inn's hearth 0.5 to 3 m from Cloud, none of his skin is burnt out (30 to 70% without rule 4's limit). **Cloud in the hall does not pass:** 0.36 (0.30 before) |
| 7. No frame costs more than 0.5 ms over the build before in the saved frames | **Not everywhere.** Path tracing's Performance costs 0.4 to 0.55 ms more, its Quality 0.65 to 0.95, ray tracing's Performance 0.4 to 0.75, its Quality 0.5 to 0.75 ([the table](recon.md#a-room-made-for-our-light-2026-12-28)). Four other ways to ask for a pixel's room saved nothing that shows over the noise |
| 8. Ray tracing has the same look as path tracing | Passes: within 0.06 of each other in both rooms |

## Open

To be seen in the game, for which the user's screen is needed:

- The mine's gate at the mock-up's moment, and the inn at its own.
- Cloud in the ship's hall, his back to its dark end, after one turn of the camera. The saved frame holds nothing that
  stands behind the camera, and the add-on remembers the lamps it has seen. If he stays too dark, the net can go by
  direction for people.
- The darker shots of the flight in Chapter 12: Barret's arm, Cid and Tifa.
- People beside a real fire: the campfires of Cosmo Canyon, the torches in the Cave of the Gi. And beside a thing that
  glows, for which people have no limit.
- The few oil lamps as orange as a fire, which get a fire's light: the one on the inn's piano, two more in Kalm, five
  on the ship's lower deck.
- Rides that move while the artists' light is at its full, such as the gondola or the buggy: our probes know the place
  outside alone, so the net says nothing there.
- Places full of signs (the Gold Saucer): is 8 times too much for what glows?
- Whether the daylight of the inn boils while the camera moves, and whether a lamp pulses at a cut because the exposure
  comes a frame late.
