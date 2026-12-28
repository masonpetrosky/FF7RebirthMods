// The game's lamps, made as strong as the camera makes them look (docs/look.md, rule 3). The artists lit their rooms by
// a bake and gave the lamps in them what a real-time renderer can afford: a wall lamp in Kalm's inn has 47 cd and ends
// after 1.5 m, in a picture whose white is 128 nits, though its glass burns in that picture as the window does. What
// lamps do to a room is in the bake, from everywhere at once. Our light has no bake, so here a lamp gets, beside its
// own light, one of its own kind that goes with its looks and reaches as far as it would be seen.
//   Which lamps: the lights that hang on a fixture's mesh reach no farther than 2.5 m in the game's levels (814 of the
// cargo ship's, 0.6 m the median), those placed by hand to light a room 2.4 to 7.5 m (gamedata/levels; 2026-12-27). A
// light of the second kind already does what it was meant to.
//   lamps::KeptList gives it to the lamps it keeps, and goes on by the game's own values.
// SPDX-License-Identifier: MIT

#pragma once

#include <vector>

namespace ff7rt::lamps {

struct Lamp;

struct LiftSettings {
  // With the light added a lamp has at the most so many times its own strength (1: none is added), so many cd, and so
  // many cd for each nit of the picture's white. (By docs/look.md's picture of Kalm's inn.)
  float times = 16, most = 800, a_nit = 6;
  // A fire has so many times all three: burning wood is as bright as many bulbs, and the artists gave the inn's hearth
  // less than its wall lamps. (By the same picture.)
  float fire = 4;
  // All of that where the game's own light ends within `cut_short` (cm), none where it reaches `far_enough`.
  float cut_short = 300, far_enough = 500;
  // The light added reaches as far as a white surface there would have this share of the picture's white by it, but no
  // farther than this (cm).
  float seen = 0.015f, reach = 800;
  // It is that of a source this large (cm): a lamp's shade and the wall behind it are no point, and a fire is its logs,
  // its flames and its hearth. Near it the game's own light is the stronger.
  float soft = 45, fire_soft = 90;
  // Lamps of one kind this near to each other (cm) share it: a chandelier's, a string's.
  float alike = 250;
  // Larger sources (cm) are no lamps: the lights of the game's cutscenes, and what fills a hall.
  float widest = 25;
};

// The light a lamp is given beside its own: how many times the lamp's own strength it has (0: none) and how far it
// reaches (cm).
struct Lift {
  float times = 0, reach = 0;
};

// What each of `lamps`, as the game has them, is given in a picture of that white (nits; 0, not known: nothing).
void LiftsFor(const std::vector<Lamp>& lamps, float white, const LiftSettings& settings, std::vector<Lift>* lifts);

// Writes it into the record of a point light, as lamp_light.hlsli reads it: `inv_radius` by the added light's reach,
// `spot_scale` its strength in the lamp's own, `direction` the own reach's inverse and `soft` squared. (A point light
// as the game has it: all of these 0 but the first, FromUniforms.)
void GiveLift(const Lift& lift, const LiftSettings& settings, Lamp* lamp);

// A lamp's own strength (cd; its colour is its irradiance at 1 cm).
float Candela(const Lamp& lamp);

// How much of a fire a lamp is, 0 to 1, by its colour, its own reach and the size of its source. The artists gave their
// lights a temperature, and up to 2,000 K, a fire's, the game puts no blue in it. Lamps have more: those of the ship's
// deck 2,300 K, the inn's on the wall 2,500. A candle's light ends within 60 cm, and what is as orange as a fire but no
// more than a point is a bulb or a lit plate. Of the 202 small point lights this finds in the game's lighting levels
// 173 are called fire or torch (of 189 of that colour and reach). A few oil lamps are among the others: nothing in
// their light tells them from a fire (2026-12-28).
float Fire(const Lamp& lamp);

}  // namespace ff7rt::lamps
