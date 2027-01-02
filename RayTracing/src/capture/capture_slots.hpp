// GPU submission slots and readback records.
// SPDX-License-Identifier: MIT
#pragma once

#include <d3d12.h>

#include <array>
#include <bitset>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "capture/capture_allocation.hpp"
#include "capture/game_passes.hpp"
#include "geometry/mesh_views.hpp"

namespace ff7rt::capture {

enum class SlotState : uint8_t { kFree, kRecorded, kSubmitted, kInFlight };
enum class Purpose : uint8_t { kSurvey, kCut, kBlas, kCheck, kDraws, kScene };  // kScene: only its timings
struct Bulk {
  enum class What : uint8_t {
    kPrefabs,
    kTriangles,
    kRuns,
    kImage,
    kDrawCounters,
    kMaskList,
    kEnvironment,
    kAlbedoList,
    kSceneCopies,
    kMeshlets
  } what = What::kPrefabs;
  uint64_t fingerprint = 0;
  uint32_t serial = 0;         // triangles and runs: the generation
  uint32_t source_offset = 0;  // the source range's offset when recorded (it must still be the group's)
  storage::Range readback;     // in bulk_
};
struct BlasBuild {
  uint64_t fingerprint = 0;
  uint32_t serial = 0, prefab = 0;
};
struct Compaction {  // a prefab's BLAS copied into less room
  uint64_t fingerprint = 0;
  uint32_t prefab = 0;
  storage::Range from, to;
};
// Who recorded a batch of characters and props (RecordDraws).
enum DrawPath : uint8_t { kPathInPlace, kPathSun, kPathPresent, kPathCheck };
// What an instance of the draw ring was when its batch wrote it (build 3 (7): a guard's note or a failed check names
// it).
struct RingInfo {
  uint64_t key = 0;     // its section's key in sections_
  uint64_t serial = 0;  // its source list's serial (0: a list processed in itself)
  uint64_t frame = 0;   // our frame the batch was recorded in
  uint32_t triangles = 0;
  // character: 0 a prop's section, 1 a character's section of its own, 2 a character (build 3 (5d): `key` its key
  // in characters_); work: 0 kept, 1 refit, 2 built; path: a DrawPath
  uint8_t character = 0, work = 0, path = 0;
};
struct Slot {
  SlotState state = SlotState::kFree;
  Purpose purpose = Purpose::kSurvey;
  PassKind kind = PassKind::kNone;
  bool texcoords = true;     // survey slots of the base pass and shadow mesh passes: the dispatch binds the UVs
  uint64_t fingerprint = 0;  // cut slots: the group and generation
  uint32_t serial = 0;
  // survey slots: the requests that went in, in order (group, ticket: an outcome counts only for the request it
  // was recorded for)
  std::vector<std::pair<uint64_t, uint32_t>> requests;
  bool owned_uv = false;
  std::shared_ptr<mesh_views::Trace> views;
  uint32_t decode_mask = 0;  // which survey requests the crash checkpoint describes
  std::vector<Bulk> bulk;
  std::vector<BlasBuild> builds;        // BLAS slots
  std::vector<Compaction> compactions;  // BLAS slots of RecordCompaction
  uint32_t mesh_view = storage::kNoWord;
  std::vector<uint32_t> mesh_builds;    // entries not visible until this list completes
  std::vector<storage::Range> scratch;  // BLAS slots: given back once the builds are done
  std::vector<uint64_t> sections;       // draw slots: the sections whose BLASes the list builds
  std::vector<uint64_t> characters;     // and the characters (build 3 (5d))
  // Draw slots: per geometry pass, in the order of its counters, the mesh section (DrawRecord::section) of a
  // character's (its bone rows are learned from them), 0 for a prop's; and its section's key (build 3 (7): the
  // guard's notes name it). The batch's kind (DrawPath) for those notes.
  std::vector<uint64_t> bone_sections;
  std::vector<uint64_t> geometry_keys;
  // CutOutSection readback belongs to one actor's mask and copy, even on a shared mesh.
  struct MaskJudgment {
    uint64_t key, copied;  // copied == 0 when no judgment was requested
  };
  std::vector<MaskJudgment> judged;
  uint8_t draw_path = 0;
  // Scene slots: its environment's groups in the order of its table (their fingerprints), their control points,
  // the scene's serial and the shot it was built in (ReadEnvironment).
  std::vector<uint64_t> scene_groups;
  uint32_t scene_points = 0, scene_room = 0, scene_serial = 0, scene_shot = 0;
  uint32_t pose_region = 0xFFFFFFFFu, pose_generation = 0;
  bool pose_refit = false;
  bool staged_foliage = false;
  uint32_t foliage_region = 0xFFFFFFFFu, foliage_built = 0;
  uint32_t leaf_levels = 0;
  // Check slots (build 3 (7)): what the scene it traced holds, to name the instances behind a failed check: its
  // serial (its layout in layouts_), then per character and prop slot what the draw ring held.
  uint32_t check_serial = 0;
  std::vector<RingInfo> check_ring;
  uint64_t use = 0;  // which allocation of the slot (a slot index alone outlives its use)
  // Staging pages read or written by this recording. Release on reset or retirement.
  static constexpr uint32_t kPage = 1u << 20, kPages = 96;
  std::bitset<kPages> stage_pages;
  void PinStage(uint32_t offset, uint32_t bytes) {
    if (!bytes || offset >= kPage * kPages) return;
    for (auto page = offset / kPage; page <= (offset + bytes - 1) / kPage; ++page) stage_pages.set(page);
  }
  uint32_t upload_bank = UINT32_MAX;
  uint32_t batch_offset = 0, batch_bytes = 0, draw_first = 0, draw_count = 0;
  uint32_t table_region = 0xFFFFFFFFu;  // scene slots: the table region its scene's instance pass reads
  uint32_t check_groups = 0, check_instances = 0, check_draw_instances = 0, samples_x = 0, samples_y = 0;
  std::vector<uint8_t> timing_kinds;  // the list's timestamp pairs resolved into this record (its first)
  uint64_t frame = 0;
  ID3D12CommandQueue* queue = nullptr;
  uint64_t fence_value = 0;
  uint64_t submit_order = 0;  // its list's submission (build 3 (7c): the slots are read in that order)
  // Taken again: as a new slot, but its vectors keep their storage (build 3 (5f): a draw slot's per-section lists
  // and a survey slot's requests stop reallocating every frame). A vector not named here is simply made anew.
  void Reset() {
    Slot fresh;
    const auto keep = [](auto& to, auto& from) {
      from.clear();
      to.swap(from);
    };
    keep(fresh.requests, requests);
    keep(fresh.bulk, bulk);
    keep(fresh.builds, builds);
    keep(fresh.compactions, compactions);
    keep(fresh.mesh_builds, mesh_builds);
    keep(fresh.scratch, scratch);
    keep(fresh.sections, sections);
    keep(fresh.characters, characters);
    keep(fresh.bone_sections, bone_sections);
    keep(fresh.geometry_keys, geometry_keys);
    keep(fresh.judged, judged);
    keep(fresh.scene_groups, scene_groups);
    keep(fresh.check_ring, check_ring);
    keep(fresh.timing_kinds, timing_kinds);
    *this = std::move(fresh);
  }
};
struct Queue {
  bool own_pending = false;  // an allocator needs a fence even when the list has no readbacks
  ID3D12Fence* fence = nullptr;
  uint64_t completed = 0;             // one snapshot per present for all slots of this queue
  uint64_t value = 0, frequency = 0;  // frequency: of its timestamps
  std::vector<uint32_t> submitted;    // slots since the last signal
};

}  // namespace ff7rt::capture
