// Stage 7 item 6 (docs/plan.md): light from what glows. The props whose section glows (stage 4's learned glow) are
// found on the GPU at every kFindFrames-th ambient light's dispatch and cut into pieces, each with the shape of what it
// covers (glow.hlsl, glow.cpp); read back once the GPU has done it, each prop is kept across frames as the lamps are
// kept (Lights, glow_lights.cpp) and its pieces are sent as glow lights after the lamps in their upload slot
// (probes::UploadLamps) for the path-traced mode's diffuse light and the bounce cache's update (glow_lights.hlsli).
// A glow light as a lamps::Lamp:
//   position        its piece's centre (world, cm)           inv_radius     1 / its prop's reach (cm: the kept list's)
//   color           its glow (absolute nits)                 source_radius  its piece's radius (cm)
//   direction       its axis times the sum of what it shows along the axis, against it and across it (cm^2)
//   spot_cos        -2 (a point light to lamps::CullSphere)   spot_scale     what it shows along its axis (cm^2)
//   key             its section's slot << 6 | its cell, + 1  extra          what it shows against its axis (cm^2)
//   marked          how open its sides are, 10 bits each from bit 0: along its axis, against it, across it (0-1023)
// What it shows toward a direction at cosine c to its axis: sqrt((s c)^2 + across^2 (1 - c^2)), s what it shows
// along the axis (c >= 0) or against it (Shows): its intensity is its glow times that (cd per nit). How open a side
// is (glow_open.hlsl) weighs only a point's pick among the lights (glow_lights.hlsli), never the light it gives.
// Beside each light its piece's box (Box: the bounds of its surface in its cell): the light it gives is its section's
// glow where a ray toward it meets that section in the box first, its rays drawn in the box (glow_lights.hlsli), so a
// prop's pieces part its surface between them.
// A point finds its light through a tree over the lights (BuildTree): it walks from the root to one light by each
// node's bound on its light there, and traces that one (glow_lights.hlsli).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "glow_shared.h"
#include "lamps.hpp"

namespace ff7rt::glow {

// The most glow lights (pieces) a frame sends.
constexpr uint32_t kMaxGiven = FF7RT_GLOW_MAX_LIGHTS;
// The given lights' room (Lights::given): the props given whole by their importance fill kMaxGiven less
// kRoomForGoing pieces, which the props going for want of room take while they fade out.
constexpr uint32_t kRoomForGoing = 128;
// A find every kFindFrames-th frame (and at a camera cut), each read once the GPU has done it, kReadFrames frames on at
// the latest (ReadPieces), the kept list's update and the lights' tree with it. Session 110 in the ship's hall: a find
// each frame met 185 glowing props (0.16 ms of GPU with the probes' rays), and the update with the tree at each upload
// took the lamps' step from 0.11 to 0.40 ms of the render thread.
constexpr uint32_t kFindFrames = 4;
constexpr uint32_t kReadFrames = 8;
// A prop with room keeps it against one up to this many times as important (lamps::Settings::keep_margin's rule: the
// props at the room's edge do not trade places as the camera moves a step).
constexpr double kRoomKeep = 2.0;

// What the find reads of a frame's scene (capture::Manager::SceneView's) and its View.
struct FindInputs {
  D3D12_GPU_VIRTUAL_ADDRESS instances = 0;  // the scene's instance descriptions, from its first
  uint32_t environment = 0;                 // its first character or prop instance
  D3D12_GPU_VIRTUAL_ADDRESS records = 0, albedo_records = 0, sections = 0, soup = 0;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;  // the View constant buffer (its PreViewTranslation)
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0;  // the frame's scene, for how open the pieces are (none: all open)
  uint32_t alpha_records = 0, section_slots = 0, soup_triangles = 0;
};

// A piece's box (world, cm; glow_shared.h's): the bounds of its surface in its cell, a margin out; a hit on its
// section is its light where it is in the box.
struct Box {
  float low[3] = {};
  uint32_t spare = 0;
  float high[3] = {};
  uint32_t spare2 = 0;
};
static_assert(sizeof(Box) == FF7RT_GLOW_BOX_BYTES, "glow_shared.h's box");

// A piece of a glowing prop as the find made it (glow_shared.h).
struct Piece {
  float centre[3];            // world, cm: the centroid of its area
  float radius;               // cm: to its farthest corner
  float glow[3];              // its section's learned glow, absolute nits
  float area;                 // cm^2
  float axis[3];              // unit
  float toward;               // cm^2: what its front faces show seen from along its axis
  float against;              // cm^2: ... from against it
  float across;               // cm^2: ... the mean from across it
  uint32_t key;               // its section's slot << 6 | its cell
  uint32_t found;             // its prop's index in the find's found list
  float open[3] = {1, 1, 1};  // how open it is along its axis, against it, across it (glow_open.hlsl)
  uint32_t spare = 0;
  Box box;  // its surface's in its cell
};
static_assert(sizeof(Piece) == FF7RT_GLOW_PIECE_BYTES, "glow_shared.h's piece");

// What lights a room with no lamp of the game's in it (docs/look.md, rule 3): the ship's hall has four chandeliers
// whose light is in the artists' bake alone, and what their glass gives as it glows is a tenth of that. So a fixture's
// glass lights the room as if it had `whites` times the picture's white, but at the most `times` its own glow, and the
// whole prop `most` cd and `a_nit` cd for each nit of the white, its own lamps' light taken off that: those that hang
// in it or within `own` cm of it. (Seen itself it is as the game draws it: far over white with the one or the other.)
// Only what burns warm to white, as the lamps (lamp_lift.hpp). At eight times the hall has three quarters of the light
// the game's picture has there, at four times half of it (2026-12-27).
struct Lift {
  float whites = 200, times = 8, most = 3000, a_nit = 60;
  float own = 50;
  // The same rule at another strength.
  Lift At(float strength) const {
    const float by = strength / times;
    return {whites * by, strength, most * by, a_nit * by, own};
  }
};

struct Settings {
  float min_nits = FF7RT_GLOW_MIN_NITS;  // a section glows from this luminance on (absolute nits; the rays' rule too)
  float floor_nits = 0.001f;  // a prop reaches as far as its light over pi, the way it shines most, is above this
  float max_reach = 5000;     // cm
  float split_radius = 60;    // cm: a prop whose box's half diagonal is within it is one piece
  float piece_size = 50;      // cm: the least side of the cells a larger one is cut by
  float min_share = 0.001f;   // a piece with less of its prop's area is left out
  float max_radius = 1000;    // cm: a larger piece is a measure gone wrong
  Lift lift;
  float white = 0;  // the picture's white (nits); 0, not known: no lift
};

// The view a find was made in, kept with it for the frame that reads its pieces some frames on: the kept
// list judges them by it (lamps::KeptList::Update's view), not by the reading frame's.
struct FindView {
  float clip[16] = {};   // the View's TranslatedWorldToClip
  float pre[3] = {};     // its PreViewTranslation
  float camera[3] = {};  // world, cm
  double seconds = 0;    // when it was recorded
  bool valid = false;    // a frustum read (else its pieces are not kept)
  bool cut = false;      // its frame began another shot (lamps::KeptList::NewView)
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// The find in `list` (our work buffer from COMMON and back to it) and its copy into the readback ring's next slot,
// stamped `frame`, its view kept with it. `steps` (tests): a timestamp after each of its steps (the clear, GlowFind,
// GlowPieces, GlowOpen) into its queries 1 to 4.
void RecordFind(ID3D12GraphicsCommandList* list, const FindInputs& in, uint32_t frame, const Settings& settings = {},
                const FindView& view = {}, ID3D12QueryHeap* steps = nullptr);

// The pieces of the oldest find not read, once the GPU has done all of it (a mark it writes last says so) or it is
// kReadFrames frames old at `frame` (RecordFind's stamps; done long since; ~0u, the frame unknown: none), or with
// `latest` the last one (the tests', the GPU idle). False when there is none to read yet or its stamp is not the one
// recorded. `found`: the props it found, `made` the pieces it made (either may be more than it kept:
// FF7RT_GLOW_MAX_FOUND, FF7RT_GLOW_MAX_PIECES); `view` its view.
bool ReadPieces(bool latest, std::vector<Piece>* out, uint32_t* found = nullptr, uint32_t* made = nullptr,
                FindView* view = nullptr, uint32_t frame = 0);

// Tests: the work buffer (glow_shared.h; COMMON between finds).
ID3D12Resource* WorkBuffer();

// R4 (docs/plan.md): what the pixel pass's glow samples met in a frame (glow_shared.h, FF7RT_GLOW_SEEN_BYTES): for
// each light given, by its index, the samples that picked it, those whose direction met its box over the horizon and
// those that met it, at a sixteenth of the base pass's pixels (its copies summed).
struct SeenCounts {
  uint32_t picks = 0, through = 0, met = 0;
};
struct SeenRecord {
  uint32_t frame = 0;              // the frame's low 16 bits
  uint32_t lights = 0;             // the glow lights given in it
  uint64_t generation = 0;         // their list's (Lights::generation)
  std::vector<SeenCounts> counts;  // `lights` of them
};
// The counts at `at` in `work` (the pixel passes' lists, probes::ListBuffer at probes::GlowSeenAt: from
// UNORDERED_ACCESS, where the pass promoted it, and back) into the next slot of a readback ring of kSeenSlots, with
// `frame` and the given list's `generation`.
constexpr uint32_t kSeenSlots = 8;
void RecordSeen(ID3D12GraphicsCommandList* list, ID3D12Resource* work, uint64_t at, uint32_t frame,
                uint64_t generation);
// The newest record the GPU has finished (its stamp, PixelBegin's, the frame recorded) and none newer read yet (the
// tests', the GPU idle: the last recorded); false when there is none. The GPU may run kSeenSlots - 1 records behind.
bool ReadSeen(SeenRecord* out);

// --- glow_lights.cpp (the CPU's, no device) ---

// The most a piece shows any way (cm^2).
float Most(const Piece& p);

// A piece as a glow light (the form above). Its reach: where its prop's light over pi, `prop_most` cm^2 (the sum of
// its pieces' Most) of its glow, falls to settings.floor_nits, within [2 radius + 50 cm, settings.max_reach]. False
// when the measure is unusable.
bool ToLamp(const Piece& p, float prop_most, const Settings& settings, lamps::Lamp* lamp);

// What a glow light shows toward `dir` (unit, from its centre), cm^2 (as glow_lights.hlsli has it).
float Shows(const lamps::Lamp& lamp, const float dir[3]);

// What BuildTree made, for the log and the tests.
struct TreeStats {
  uint32_t lights = 0, nodes = 0;
  uint32_t depth = 0;  // the most steps from the root to a light
};

// The tree over `count` glow lights (the form above; at most kMaxGiven): glow_shared.h's nodes, appended to `out`.
// A light's bound: its sphere; its light, its glow's luminance times the most it shows any way times its most open
// side's openness (at least 1/16), times `scale`'s (R4's learned visibility, Lights::Learn; none: 1); its cone, the
// directions its faces show (Shows: along its axis alone, a flat one; also across it, the half sphere; also against
// it, two-sided where flat, else every way). A node's: the sphere round its children's, the sum of their light, the
// cone round theirs. Split at the median of the longest side of its lights' centres (its shape owes nothing to the
// light).
void BuildTree(const lamps::Lamp* lights, uint32_t count, std::vector<uint8_t>* out, TreeStats* stats = nullptr,
               const float* scale = nullptr);
// R4: `tree`'s (BuildTree's over these lights, alone in it) nodes' light anew with `scale`: its leaves' as BuildTree
// makes them, each node's the sum of its children's (a node's children come after it).
void RefitTree(const lamps::Lamp* lights, uint32_t count, const float* scale, std::vector<uint8_t>* tree);

// The kept list's settings for the glowing props (lamps::Settings::follow): kept 300 s as the lamps are; one found
// in two reads in a row before it is given (in a new view's first at once: Lights); never dropped for being in view and
// not found (the game culls a prop hidden behind a wall) unless it came or moved within a second; no marks (the probes
// do not light by them); their light in and out over a quarter second where the view did not bring them (a prop the
// game began or stopped drawing in view).
lamps::Settings KeptSettings();

// The glowing props across frames: a lamps::KeptList of their own keeps one lamp a prop (at the area centroid of its
// pieces, its source radius the sphere round them, its section's slot + 1 its key, its glow its colour, the index of
// its pieces' set in `extra`), with KeptSettings; each read that finds a prop again brings its pieces anew (the game
// may draw another of its meshes, cut otherwise).
class Lights {
 public:
  // A read's pieces, the view they are for (lamps::KeptList::Update's) and the time (s). `lamps`: the game's, as they
  // are given (Settings::lift).
  void Update(const std::vector<Piece>& pieces, const Settings& settings, const float clip[16], const float pre[3],
              const float camera[3], double now, const std::vector<lamps::Lamp>& lamps = {});
  // The kept props' pieces as glow lights (and those of the props going), each with its prop's share of its light
  // (its fade). Whole props, by their importance at the camera (their light, the sum of BuildTree's leaves', times
  // their share over their distance squared, at least their radius squared): the most important while their pieces
  // fit in kMaxGiven less kRoomForGoing, then the props going for want of room, while the list has room for them (one
  // past it goes at once). A prop's light comes and goes with its room over the kept list's fade (KeptSettings: a
  // quarter second; at once in a new view), and a prop new to the list has its room's share at once: its coming is
  // the kept list's. Session 110 (the ship's hall after one turn, 336 props kept): the nearest props' pieces to
  // kMaxGiven, as before, left the farthest props' light out mid-prop and at once as the camera moved. A prop without
  // room gives no light, and a ray's first hit on it takes none of its glow (glow_shared.h's rule): its capped 8 nits
  // at most, under 4% of its light as a glow light.
  const std::vector<lamps::Lamp>& given() const { return given_; }
  // The last update's props that wanted room (a set and a share of their light) and had none, those of them still
  // going, and those going past kMaxGiven (cut at once).
  struct RoomStats {
    uint32_t past = 0, going = 0, cut = 0;
  };
  const RoomStats& room_stats() const { return room_; }
  // Their pieces' boxes, one a light given.
  const std::vector<Box>& given_boxes() const { return given_boxes_; }
  // The tree over the lights given (BuildTree's nodes), built at each update with them: an upload copies it.
  const std::vector<uint8_t>& tree() const { return tree_; }
  const TreeStats& tree_stats() const { return tree_stats_; }
  // The props kept (lamps::KeptList::lamps: one a prop, as above).
  const std::vector<lamps::Lamp>& props() const { return kept_.lamps(); }
  const lamps::Stats& stats() const { return kept_.stats(); }
  // What the first update of a new view brought: the props there at once (0: none new to the list), and the box within
  // which one of them, or of the others given, lights a white surface by a hundredth of the picture's white or more
  // (world, cm). The probes take that for another shot's light (probes::NewShot).
  struct Arrival {
    uint32_t props = 0;
    float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
  };
  const Arrival& arrival() const { return arrival_; }
  // The props of the last update that were given more light than they glow with, and the strongest one's light (cd, the
  // mean of all ways).
  uint32_t lifted() const { return lifted_; }
  float strongest() const { return strongest_; }
  void NewView() {
    kept_.NewView();
    new_view_ = true;
  }
  void Clear();

  // R4 (docs/plan.md): the walk learns which lights show. Each update makes a generation of the given list (a
  // SeenRecord's indices are its generation's). Learn takes a frame's counts (ReadSeen's): each light, known by its
  // key and position (within kSeenNear cm), keeps running sums of its samples through its box and of those that met it
  // (the record's added to `keep` of the last); its prop's visibility is (its pieces' met + prior) / (their through +
  // prior), and its own (met + prior x its prop's) / (through + prior): a piece seen little takes its prop's (session
  // 111: the deck's discs, 90 pieces, each held near 2 / its through by a prior of 1). Its light in the tree is times
  // its visibility to the `power`, at least `floor` (a hidden light stays sampled enough to be learned again when it
  // shows); the tree's light refitted (RefitTree). False where the record's generation is not kept (kGenerations).
  // The power a half (session 111): PathGlow's roulette takes the factor again (its keep), so a light's rays go as
  // its visibility.
  // Forget (a camera cut): nothing learned (today's tree until the next count), the records before it dropped.
  struct Learning {
    float floor = 1.0f / 256;
    float power = 0.5f;
    float prior = 2;
    float keep = 0.5f;
  };
  static constexpr uint32_t kGenerations = 8;
  static constexpr float kSeenNear = 5;
  static constexpr uint64_t kSeenForget = 64;  // a light not given for this many generations is let go
  uint64_t generation() const { return generation_; }
  bool Learn(const SeenRecord& record);
  void Forget();
  void SetLearning(const Learning& learning) { learning_ = learning; }
  // Each given light's factor in the tree (1 where nothing is learned).
  const std::vector<float>& given_scale() const { return given_scale_; }
  // The last record learned: its picks' share on lights it left under 1% visible (the floor's), the least factor of a
  // light met a quarter of the time or more in it (through 64 times or more; 1 none), and the lights it counted.
  struct SeenStats {
    uint64_t records = 0, dropped = 0;
    double hidden_picks = 0;
    uint64_t picks = 0, through = 0, met = 0;  // the last record's sums
    float least_shown = 1;
    uint32_t lights = 0;
  };
  const SeenStats& seen_stats() const { return seen_stats_; }

 private:
  struct Seen {
    uint32_t key = 0;  // 0: free
    float position[3] = {};
    double through = 0, met = 0;
    uint64_t given = 0;  // the last generation that gave it
  };
  void AssignSeen();                  // a generation of the given list, each light's Seen
  void Rescale();                     // given_scale_ from the running sums, by prop
  std::vector<uint32_t> given_prop_;  // each given light's prop (its run of the list: Update's order)
  std::vector<Seen> seen_;
  std::vector<uint32_t> seen_free_;
  std::unordered_map<uint32_t, std::vector<uint32_t>> seen_by_key_;
  std::vector<uint32_t> given_seen_;  // each given light's in seen_
  std::vector<float> given_scale_;
  struct Generation {
    uint64_t number = 0;
    std::vector<uint32_t> seen;
  };
  Generation generations_[kGenerations];
  uint64_t generation_ = 0;
  Learning learning_;
  SeenStats seen_stats_;

  struct Set {
    float glow[3] = {};
    double light = 0;                 // its lights' light (BuildTree's leaves', summed)
    float cd = 0;                     // and as a lamp's: the mean of all ways
    uint64_t update = 0;              // the update that made it
    std::vector<lamps::Lamp> lights;  // empty: free
    std::vector<Box> boxes;           // their pieces'
  };
  std::vector<Set> sets_;
  std::vector<uint32_t> free_;
  uint64_t updates_ = 0;
  lamps::KeptList kept_;
  std::vector<lamps::Lamp> found_, given_;
  std::vector<Box> given_boxes_;
  std::vector<uint8_t> tree_;
  TreeStats tree_stats_;
  // Each of kept_.given()'s props' share of its room, linear in time (-1: none yet), carried by kept_.remap().
  std::vector<float> room_fade_;
  double last_now_ = 0;
  bool new_view_ = true;
  RoomStats room_;
  // The game's lamps along x, for what hangs in a prop.
  struct Hung {
    float at[3];
    float cd;
  };
  float LiftOf(const lamps::Lamp& prop, const Set& set, const Settings& settings) const;
  std::vector<Hung> hung_;
  uint32_t lifted_ = 0;
  float strongest_ = 0;
  Arrival arrival_;
};

}  // namespace ff7rt::glow
