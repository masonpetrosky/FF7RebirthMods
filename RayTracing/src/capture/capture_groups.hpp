// Environment group generations and their staged geometry.
// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "capture/capture_allocation.hpp"
#include "capture/cut_history.hpp"
#include "capture/game_passes.hpp"
#include "capture/survey.hpp"

namespace ff7rt::capture {

struct CopyRequest {
  bool active = false, done = false;
  uint64_t planned = 0;  // frame
  uint32_t mask = 0, status_word = storage::kNoWord, ticket = 0;
  uint32_t destinations[5] = {}, counts[5] = {};
};
// One generation of a group: a cut of its resident mips and what is built from it.
enum class Stage : uint8_t {
  kNone,      // no generation
  kCopying,   // waiting for the copies; the cut is recorded at a close once they are done
  kCut,       // its cut recorded
  kSize,      // cut; the size request
  kDecode,    // sized; the decode request
  kBuild,     // decoded; the BLASes (once the prefabs are known)
  kComplete,  // the generation in use
};
enum class PrefabState : uint8_t { kEmpty, kReuse, kWanted, kRecorded, kBuilt };
struct Run {                                   // a mesh's cut (cut.hlsl's runs, the first entry left out)
  uint32_t meshlets = 0, root = 0, limit = 0;  // limit: float bits
  bool operator==(const Run&) const = default;
};
// The captured Gongaga blade has four disjoint cuts. Its group has one mesh per prefab at the
// blade and matching mesh/prefab counts, so the three extra mesh numbers also name their prefabs.
constexpr uint32_t kGrassMesh = 5, kGrassCount = 27, kGrassExtra = 3;
constexpr uint32_t kGrassRuns = kGrassCount + kGrassExtra;
struct Generation {
  bool grass_lods = false;
  Generation() { size.status_word = decode.status_word = storage::kNoWord; }
  Stage stage = Stage::kNone;
  uint32_t serial = 0;
  uint64_t started = 0, since = 0;  // frames: when it started, when it entered its stage
  uint64_t guarded_frame = ~0ull;   // one culling watch even when several passes can take the decode
  uint64_t cut_frame = 0;           // when the cut was read back, including any wait for Size
  storage::Range runs, entries;     // the cut, in work_
  uint32_t cut_counters[4] = {};
  std::vector<Run> cut;                // per mesh, read back
  std::vector<uint8_t> changed;        // per mesh, a rebuild's: its cut differs from the generation in use
  bool moved = false;                  // the resident mips changed since its copy, with nothing lost that it takes
  survey::DecodeRequest size, decode;  // mode 0: not planned; status_word storage::kNoWord once done
  storage::Range mesh_triangles, entry_offsets, mesh_base, uv_stage;  // in work_
  storage::Range wind_indices;  // three compact vertex indices per triangle, in this generation's BLAS order
  bool wind_mapped = false;
  uint32_t foliage_mapped = 0;
  std::vector<uint32_t> triangles, bases;  // per mesh (read back) and their prefix sums
  std::vector<storage::Range> soup;  // in soup_, in triangles: the pieces of decode.soup, which says what lies where
  uint32_t decode_counters[6] = {};  // decode_core.hlsli's, of the dispatch that ran the decode
  bool planned = false;              // the prefab states below are set
  std::vector<PrefabState> prefabs;
  std::vector<storage::Range> blas;      // per prefab, its own (a reused one is the other generation's)
  std::vector<uint64_t> blas_addresses;  // per prefab (0: none)
  // Per prefab with a BLAS of its own: what a compacted copy of it takes (0: not known yet, nothing to gain, or its
  // copy under way or in use), and how many are not 0 (RecordCompaction).
  std::vector<uint32_t> compact;
  uint32_t to_compact = 0;
  uint32_t unbuilt = 0, unrecorded = 0;  // prefabs wanted or recorded; wanted
  uint32_t cursor = 0;                   // no prefab before it is wanted
  // In use: per mesh its record for ray queries (mesh_records.hlsl), in records_ (and its albedo record in
  // albedo_records_), written with the group's masks of version records_masks (storage::kNoWord: not written yet) and
  // its albedo of version records_albedo.
  storage::Range records;
  uint32_t records_masks = storage::kNoWord, records_albedo = storage::kNoWord;
  bool records_written = false;
  // Its decode was offered to a shadow mesh pass without texture coordinates (after waiting stuck_frames for one
  // with them): its UVs may be zero, so it is built again when a pass with them finds it in use.
  bool uv_less = false;
};
struct Group {
  uint64_t wind_report = 0;  // last diagnostic sample for a drawn placement group
  uint32_t wind_stable = 0;
  uint64_t fingerprint = 0;
  uint64_t first_frame = 0, last_frame = 0, replaced_frame = 0;
  uint32_t global = 0xFFFFFFFFu;
  // Per pass kind, the frame of the last survey of it that found the group (0: none yet; the masked prepass and
  // the albedo keep theirs in masks and albedo). The stuck line gives them: a group out of the main view is found
  // by the shadow mesh passes alone (session 34).
  uint64_t found_frame[kPassKinds] = {};
  uint64_t drawn_frame = 0;  // and of the last one of a mesh pass whose work list drew it, not only its batch held it
  uint32_t counts[kPassKinds][5] = {};
  float origin[3] = {};
  bool has_origin = false, logged = false;
  // Build 61 (NoteFit): out of our scene, the game drawing it no more; drawn by the game in a view ours fit; the
  // last frames whose base pass surveys found it, as recorded (a ring: a judgement is read some frames after the
  // frame it judged, and while a watch runs the base pass finds the group every frame since); the judgements read
  // that named it.
  bool absent = false, fit_drawn = false;
  uint64_t absent_from =
      0;  // build 63: out at a cut, a base pass find recorded before this frame does not bring it back
  static constexpr uint32_t kDrawnFrames = 16;
  uint64_t drawn_at[kDrawnFrames] = {};
  uint32_t drawn_next = 0;
  uint64_t named = 0;
  // Its last naming while it was neither: when read, the frame judged, the instance.
  uint64_t named_frame = 0, named_judged = 0;
  uint32_t named_instance = 0;
  uint64_t mips_hash = 0;           // the culling survey's latest
  uint64_t copied_mips_hash = 0;    // the mips the latest copy holds
  uint64_t mips_changed_frame = 0;  // when they first differed (0: they do not)
  CutHistory cuts;
  uint64_t table_changed = 0, uv_seen = 0;
  bool rejected = false;       // the pending copy was invalidated by a change in residency
  bool mips_verified = false;  // the winning copy's own survey, never its prediction
  // A changing mip table retires the ticket and allocations. It must not
  // restart the wait for a shadow-only mesh with every retry.
  uint64_t first_size = 0;
  uint64_t ShadowAge(uint64_t frame) const { return frame - (first_size ? first_size : next.since); }
  uint64_t rebuild_frame = 0;  // when the last generation started
  // Session 110 (Settings::coarsen_frames): a rebuild found the resident mips' cut only coarser than the one in use
  // and left it, the first such at this frame (0: none stands); the rebuild now planned is to take it.
  uint64_t coarser_frame = 0;
  bool take_coarser = false;
  bool redo_copy = false;  // build 3 (7c): a decode was dropped as stale: the mips are copied again before the next
  CopyRequest copy[kPassKinds];          // culling, LOD, meshlet
  storage::Range copies[kPassKinds][5];  // in copies_ (array 0 = control points)
  // Prefabs (PrimitiveInfos +0 first mesh, +4 last mesh), read back once, and whether any has the LOD hierarchy
  // (+12 bit 1; a group with none is never seen by the LOD pass: its meshes are flat, capture_cut.hlsl).
  bool prefabs_requested = false, prefabs_known = false, lod_prefabs = true;
  std::vector<std::pair<uint32_t, uint32_t>> prefabs;
  std::vector<std::array<float, 4>> spheres;  // their bounding spheres (+96): centre in the prefab's space, radius
  // The least size on screen its culling passes keep, the least of them (survey::SurveyRecord; 0: none read yet).
  float least_size = 0, lod_scale = 0;
  std::pair<uint32_t, uint32_t> MeshRange(uint32_t p) const {
    return p < prefabs.size() ? prefabs[p] : std::pair{p, p};
  }
  Generation active, next;  // in use (kComplete, or kNone before the first is done); being built
  // Captures of its materials through the game's own tables (game_survey.hlsl): its masks at the masked prepass
  // ("Masks"), its base colour and metallic at the base pass ("Albedo", stage 4). Each a table of records in work_
  // (zeroed in the list of its first round), the pool slots its materials hold, the round in flight. The game
  // records a pass in several parallel lists and a round runs in one (its claims, copies and readback in order):
  // each goes to the list that closes `target`-th in its frame among those with dispatches of its pass, and one
  // that claims nothing moves the next to the following list (session 30: rounds in the first list alone never
  // reached the materials the other seven drew).
  struct Capture {
    storage::Range table;
    std::vector<uint32_t> slots;
    std::vector<uint32_t> replaced;  // old masks still addressed by the active mesh records
    uint64_t seen_frame = 0;         // the last survey of its pass that found the group
    uint64_t next_round = 0;         // the frame its next round is due (Manager::EndRound)
    uint32_t target = 0;             // the list (in close order) its next round goes to, modulo the lists in a frame
    uint32_t empty_rounds = 0;       // rounds in a row that claimed nothing
    uint32_t version = 0;            // rounds that captured something
    struct Round {
      bool active = false;
      uint32_t status_word = storage::kNoWord, ticket = 0, first_slot = 0, capacity = 0;
      storage::Range list;  // in work_
    } round;
  };
  Capture masks, albedo;
};

}  // namespace ff7rt::capture
