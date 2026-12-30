// The lamps found in the picture (lamp_scan.hpp), remembered. The game gives a light of its own to most of what looks
// like a lamp, but not to all: the chandeliers of the ship's hall are the brightest things in it and light nothing.
// What lights in the picture lights the room (docs/look.md, rule 3), so each of these becomes a lamp of the kept list
// (lamps.hpp), as strong as it looks (lamp_lift.hpp), and stays one when the camera turns away.
//   A scan gives what glows cell by cell. Cells near each other are one lamp, at the middle of their light. It counts
// once it stands still: what glows in a hand or on a cart is no lamp of the room. (After a cut two scans that agree
// will do, or a new shot would light up late.) It is forgotten when the camera sees its place and nothing glows there;
// not when somebody walks before it.
//   A place hangs up the same lamp many times, and the one over the camera is not in the picture. So where the scene
//   has
// the mesh of a found lamp again, there is another one as strong, until the camera sees that it is dark.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <vector>

#include "lamps/lamps.hpp"

namespace ff7rt::lamp_scan {

// What glows within one cell of the world, as the camera sees it.
struct Cell {
  float place[3];   // world, cm: the middle of its light
  float cd[3];      // its strength toward the camera
  float facing[3];  // the way it faces times that strength (cd, as luminance)
  float area;       // m^2, as the camera sees it
};

// A place the next scan looks at, to tell a lamp that is out from one that is hidden.
struct Look {
  float place[3], radius;  // world, cm
};

// The lamp whose copies the next scan finds: the other pieces of the environment, or the other props, of the mesh that
// its glass is of.
struct Ask {
  uint32_t id = 0;  // 0: none
  Look glass = {};  // the lamp, and how far round it its glass is
  float facing[3] = {};
  float within = 0;  // cm from the camera: copies farther off do not count
};

// Where the lamp is in one of those, and the way it faces there.
struct Copy {
  float place[3], facing[3];  // world, cm
};

struct Scan {
  uint32_t frame = 0;    // the game's frame it is of
  float camera[3] = {};  // world, cm
  double seconds = 0;
  float least = 0, farthest = 0;  // what is darker (nits) or farther (cm) was no lamp to it
  bool cut = false;               // the first of a new shot
  std::vector<Cell> cells;
  // The lamps whose places it looked at, and how many of each one's points the camera saw (of FF7RT_SCAN_POINTS).
  std::vector<uint32_t> ids, seen;
  // The lamp asked about (0: none), whether its glass is a prop's and its mesh was found, how many copies of it there
  // are, and those it had room for (FF7RT_SCAN_MOST_COPIES).
  uint32_t asked = 0, all_copies = 0;
  bool prop = false, named = false;
  std::vector<Copy> copies;
};

class FoundLamps {
 public:
  struct Settings {
    // A lamp's glass is some times as bright in the picture as white is, a real one hundreds of times. So a lamp gives
    // so many `times` what it shows if it is `small` or smaller (m^2, as the camera sees it: a bulb, a shade), and the
    // more the larger it is, but by its width alone, up to a chandelier's (`large`). From there on ever less, down to
    // what it shows: a window, a screen or a lit wall is as bright as it looks (`flat`). 0: no lamp of these is given.
    float times = 24, small_area = 0.035f, large_area = 0.6f, flat_area = 4;
    float together = 100;  // cells this near to each other (cm) are one lamp
    float before = 25;     // it shines from this far before its glass (cm)
    // Standing still: no farther from its place so far than this (cm), a share of its distance and one of its size, so
    // many scans in a row, or `at_a_cut` of them within `new_shot` scans of a cut.
    float still = 2, still_far = 0.0015f, still_size = 0.05f;
    uint32_t still_scans = 8, at_a_cut = 2, new_shot = 12;
    float least = 0.5f;  // weaker ones are none (cd, as they show)
    // Its strength is the mean of these many scans that saw all of it, and is followed once it is so much another.
    uint32_t mean_scans = 32;
    float other = 0.25f;
    uint32_t dark_scans = 12;   // out: its place seen, and dark, so many scans in a row
    double keep_seconds = 300;  // since it was last seen lit
    float reach = 22400;        // cm from the camera: past it forgotten (as lamps::Settings::reach)
    uint32_t most = 256;        // those that light the camera's place the most
    // Whether a lamp's copies are lamps too; how often each lamp in the picture is asked for them (seconds: the place's
    // pieces come and go as one walks), and how far from the camera they count (cm).
    bool copies = true;
    double copies_every = 3;
    float copies_within = 10000;
  };
  // How many times what it shows a lamp of that size (m^2) gives.
  static float Times(float area, const Settings& settings);
  // What one scan found. (Scans come in their order.)
  void Take(const Scan& scan, const Settings& settings);
  // Adds the lamps that count to `lamps`, as the game would draw them, with all the light they are to have.
  void Give(const Settings& settings, std::vector<lamps::Lamp>* lamps) const;
  // Where the next scan is to look, and whose places those are; and whose copies it is to find, each lamp in the
  // picture in its turn.
  void Looks(std::vector<Look>* looks, std::vector<uint32_t>* ids) const;
  Ask Asks(const Settings& settings);
  void Clear() { *this = {}; }
  size_t size() const { return entries_.size(); }  // with those that do not count yet
  size_t copies() const;                           // the copies the camera has not seen yet

 private:
  struct Entry {
    uint32_t id = 0;
    bool counts = false;
    float place[3] = {}, goes_to[3] = {};  // its glass, and where it is moved to little by little
    float facing[3] = {};                  // the way it faces, of length 1 for a sheet, less for a globe
    float cd[3] = {}, seen_cd[3] = {};     // what it shows: as given, and the mean of the last scans that saw all of it
    float area = 0, spread = 0;            // m^2; cm round its middle
    float placed_cd = 0;                   // how strong it was where its place was taken
    double last_lit = 0;
    uint32_t still = 0, missed = 0, dark = 0, means = 0;
    bool follows = false;
    bool copy = false;  // a lamp because another of its mesh is one, `from`: not seen lit yet
    uint32_t from = 0;
    bool alone = false;       // a copy of it was seen dark: they are none, and it is not asked for them again
    bool in_picture = false;  // the last scan saw it lit
    double asked = -1e9;      // when its copies were last asked for,
    float share = 1;          // and within how much of Settings::copies_within, so that all of them have room
  };
  struct Out {
    float place[3];
    double since;
  };
  struct Sum;
  // True: it counts from this scan on.
  bool See(Entry* e, const Sum& sum, uint32_t seen, const Scan& scan, const Settings& settings);
  void TakeCopies(const Scan& scan, const Settings& settings);
  Entry* Add();
  std::vector<Entry> entries_;
  std::vector<Out> out_;  // places the camera saw dark: no copy is a lamp there
  double now_ = 0;        // the last scan's
  uint32_t next_id_ = 1;
  uint32_t since_cut_ = ~0u;
};

}  // namespace ff7rt::lamp_scan
