// The environment capture inside the game (docs/plan.md, "Stage 1 in game: the capture"), with no ReShade in it so
// an offline test can drive it over simulated frames. Per rendering group, keyed by the fingerprint of its control
// points, it runs:
//   surveys  at the game's culling-chain dispatches (recorded just before the game's own; the caller puts the game's
//            compute state back) and base pass dispatches (at the command list's close), every `survey_every` frames
//            and whenever requests of that kind are pending;
//   copies   of the culling, LOD and meshlet passes' arrays into our copies buffer, repeated until a survey reports
//            them done;
//   then a generation: the cut on the copies (its runs read back), the size and decode through the base pass's own
//            tables (the meshes' triangle counts read back, then their triangles into the generation's soup), and a
//            BLAS per prefab (a range of meshes, PrimitiveInfos read back once), one geometry per mesh;
//   the check once per `RequestCheck`: every complete group's control points become TLAS instances, the TLAS is built
//            and rays from the camera through the game's depth samples are traced against it.
// Streaming: when a group's resident mips change (the culling survey hashes them), the mips are copied again and a new
// generation is built beside the one in use, which stays in use until the new one is complete. Only the prefabs with
// a mesh whose cut changed get new BLASes; the others keep theirs (a mesh with the same cut decodes to the same
// triangles in the same order). Rebuilds are spaced `rebuild_frames` apart per group, `max_rebuilding` groups at a
// time, and BLAS builds are budgeted per frame.
// GPU cost: a timestamp pair brackets each block of our work (a chain survey; at a close the base pass surveys, the
// cuts, the BLAS builds, the check), resolved at the list's close into its first record and summed per log window.
// Readbacks: each list's records and range reads are copied to readback buffers at its close; when the list is
// submitted (ReShade's execute event, which comes before the submission) they are tied to that queue, and at the next
// present we signal a fence on the queue; they are read once the fence has passed. Every buffer's state is tracked
// per list (implicit promotion from COMMON at first use, explicit transitions after that).
// A group is kept until the global slot it was seen in shows another group and it has not been seen since.
// Thread-safe: the game records command lists on several threads.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "draws.hpp"
#include "survey.hpp"

namespace ff7rt::capture {

struct Settings {
  uint32_t copies_mb = 256, work_mb = 256, soup_mb = 512, blas_mb = 1024, scratch_mb = 256;
  uint32_t survey_every = 60;  // frames between surveys of every dispatch
  uint32_t max_instances = 1u << 18;
  uint32_t check_step = 4;    // the check traces every check_step-th pixel in x and y
  bool check_image = false;   // read the check's distances back for an image
  // A group whose resident mips changed is rebuilt at most every rebuild_frames frames, max_rebuilding at a time.
  uint32_t rebuild_frames = 300, max_rebuilding = 2;
  // Work that has waited this long for a pass that does not come (its group out of view) is only offered at the
  // surveys of every dispatch, and a rebuild waiting so no longer counts against max_rebuilding.
  uint32_t stuck_frames = 300;
  // BLAS builds recorded a frame, at most (at least one: a prefab larger than the triangle budget is built alone).
  uint32_t blas_builds_per_frame = 64, blas_triangles_per_frame = 1u << 19;  // ~1.5 ms of CPU at 64 builds
  // Masks of the environment's masked materials: slots of 32 KB in the pool (survey::kMaskSlotBytes).
  uint32_t mask_slots = 1024;
  // Stage 2, the scene every frame: the characters' and props' sections are kept with their BLASes (a character is
  // skinned again and its BLAS refit every frame, built again every character_rebuild_frames), the environment's
  // instances are written at each frame's first base pass close, and the frame's TLAS is built at the sun's draw.
  bool frame_scene = true;
  uint32_t character_rebuild_frames = 64;
};

// The base pass's scene depth and constant buffers, for the check.
struct DepthInfo {
  ID3D12Resource* depth = nullptr;  // the depth plane is read through an SRV of `srv_format`
  DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, globals = 0;  // View (b1) and $Globals (b0) of that dispatch
};

// A skinned or GPU scene draw of the base pass as the add-on finds it at the draw (docs/plan.md, "Stage 1 in game:
// characters and props"): its section's geometry in the game's buffers, its instances' placement, and the descriptor
// heap its BoneMatrices or GPU scene descriptor lives in (bound at the close for our passes).
struct DrawRecord {
  bool skinned = false;
  draws::Geometry geometry;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, primitive = 0;  // View; characters: Primitive
  // The frame it belongs to: its View's View_StateFrameIndex, read by the CPU from the game's upload buffer (a frame's
  // lists may close while the next frame's close: its View tells them apart). ~0: not read.
  uint32_t view_frame = 0xFFFFFFFFu;
  D3D12_GPU_VIRTUAL_ADDRESS ids = 0;                  // props: the first drawn instance's primitive ID
  uint32_t id_stride = 4, id_bytes = 0, instance_count = 1;
  D3D12_GPU_DESCRIPTOR_HANDLE scene = {};
  ID3D12DescriptorHeap* heap = nullptr;
  bool casts = true;  // the game draws this section into its shadow maps; false: our sun's rays pass through it
  // A section the game cuts out by a mask in its shadow pass (its shadow pixel shader reads Material_Texture2D_5),
  // with the base pass's descriptor of that texture (in `heap`) and geometry.uvs set: rays test its mask. `section`
  // names it across frames (its index buffer range), for its mask's pool slot.
  bool masked = false;
  D3D12_GPU_DESCRIPTOR_HANDLE mask = {};
  uint64_t section = 0;
};

// What one command list did with us. Lives with the command list (ReShade private data, or the test).
struct ListWork {
  struct Base {
    survey::GameBindings game;
    ID3D12DescriptorHeap* heap = nullptr;
  };
  // kReadPixel: read by pixel shaders too (the sun's pass).
  enum class State : uint8_t { kCommon, kUav, kRead, kReadPixel, kCopySource, kCopyDest };
  std::vector<uint32_t> records;  // record slots written in this list
  std::vector<std::pair<uint32_t, uint8_t>> timings;  // timestamp pairs in this list: first query, block kind
  std::vector<Base> bases;        // base pass dispatches, surveyed at the close
  std::vector<Base> masked;       // masked prepass dispatches: their masks at the close
  std::vector<DrawRecord> draws;  // characters and props drawn, processed at the close
  DepthInfo depth;                // the last base pass dispatch's, for the check and the frame's scene
  bool depth_touched = false;     // a barrier on the depth came after it: no check in this list
  uint32_t draw_first = 0, draw_count = 0;  // this list's character and prop instances, a block of the draw ring
  bool check_sampled = false;               // this list samples the check (attributed to a frame when submitted)
  uint32_t sun_timing = 0xFFFFFFFFu;  // the sun pass's open timestamp pair (AtSunDraw to AtSunPassDone)
  State survey = State::kCommon, copies = State::kCommon, work = State::kCommon, soup = State::kCommon,
        soup_uv = State::kCommon, instances = State::kCommon, masks = State::kCommon, mesh_records = State::kCommon,
        scene_instances = State::kCommon, draw_instances = State::kCommon;
  void Clear() { *this = ListWork{}; }
};

// One window's check (counters as depth_check.hlsl writes them).
struct CheckResult {
  uint64_t frame = 0;
  uint32_t samples = 0, sky_both = 0, sky_ours_hit = 0, game_hit_ours_missed = 0, within = 0, farther = 0,
           nearer = 0;
  uint32_t bins[64] = {};
  uint32_t samples_x = 0, samples_y = 0;
  std::vector<float> image;  // per sample: ours, the game's (cm; -1 miss or sky), when check_image
  uint32_t groups = 0, instances = 0, draw_instances = 0;
};

class Manager {
 public:
  // Our GPU work, timed per kind of block.
  // kCheck: the check's depth sample and its rays; kTlas: its instances and TLAS build (both once per check).
  // kDraws: the characters and props every frame; kScene: the frame's environment instances and its TLAS; kSunPass:
  // the sun's pass in game (both every frame).
  enum TimingKind : uint8_t {
    kChainSurveys, kBaseSurveys, kCuts, kBlasBuilds, kCheck, kDraws, kTlas, kScene, kSunPass, kTimingKinds
  };
  bool Initialize(ID3D12Device* device, const Settings& settings, std::string* error);
  void Shutdown();

  // Cheap: whether this kind of dispatch should be surveyed now (the base pass: or its close is needed, every frame
  // with the scene every frame).
  bool Wants(PassKind kind) const { return wants_[static_cast<int>(kind)].load(std::memory_order_relaxed); }
  // For tests (between frames): whether the next base pass closes survey their dispatches.
  bool base_surveys_wanted() const { return base_surveys_; }

  // A culling-chain dispatch is about to run with the game's state set (its descriptor heap bound): records our
  // survey and the pending copies. True when it recorded something; the caller then puts the game's compute root
  // signature, root arguments and pipeline back.
  bool AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game);

  // Cheap: whether the base pass's skinned and GPU scene draws are wanted now (the frame a check samples).
  bool WantsDraws() const { return draws_wanted_.load(std::memory_order_relaxed); }
  // Such a draw, processed at the list's close: its geometry, a BLAS, its instances for the frame's check.
  void AtDraw(ListWork* work, const DrawRecord& record) {
    if (work->draws.size() < kMaxDrawsPerList) work->draws.push_back(record);
  }

  // A base pass dispatch, surveyed (and decoded) at the list's close through `heap`; `depth` for the check.
  void AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                      const DepthInfo& depth);

  // A masked prepass dispatch: the masks its batch reads, captured at the list's close through `heap`.
  void AtMaskedDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);

  // Just before the list is closed (nothing of the game's follows): the base pass surveys and decodes, the cuts and
  // BLAS builds due, the check if one is wanted, and the copies to the readback buffers. Binds descriptor heaps and
  // leaves our state bound.
  void AtClose(ID3D12GraphicsCommandList* list, ListWork* work);

  // The list is about to be submitted to `queue`; or it was reset without being submitted.
  void AtExecute(ID3D12CommandQueue* queue, ListWork* work);
  void AtReset(ListWork* work);

  // At present (before it, on the queue it presents with): the check sampled in this frame, recorded in our own command
  // list after all of the frame's lists; then fences for this frame's submissions, the readbacks that are done, the
  // rebuilds due, the next frame's wishes.
  void AtPresent(ID3D12CommandQueue* queue);

  // The check runs at the next base pass close with depth information and complete groups.
  void RequestCheck() { check_wanted_ = true; }

  // Stage 2. What the sun's pass reads: this frame's TLAS and the masks' buffers, all readable by pixel shaders in the
  // list given to AtSunDraw.
  struct SceneView {
    D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;
    uint32_t instances = 0;
  };
  // At the sun's draw, in the game's list, before our pass: this frame's scene and TLAS, recorded the first time it is
  // asked for in the frame: the environment's instances by a compute pass with `view` (the sun's View constant
  // buffer), the characters and props of the lists submitted since the last present, the TLAS. The caller puts the
  // game's compute state and pipeline back. False, with why, when there is no scene; true starts the timing of the
  // pass, which AtSunPassDone ends.
  bool AtSunDraw(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view, SceneView* scene,
                 std::string* why);
  void AtSunPassDone(ID3D12GraphicsCommandList* list, ListWork* work);
  // Stage 2 switched on and off (the add-on's key): off, the characters and props are no longer processed every frame
  // (only in a check's frame) and no scene is built, so the switch compares the cost too.
  void SetSceneOn(bool on) { scene_on_ = on; }

  // Log lines since the last call, and the checks done since (taken).
  std::vector<std::string> Report();
  std::vector<CheckResult> TakeChecks();

  // Running totals since Initialize (the log's numbers per window are their differences).
  struct Stats {
    uint64_t surveys[kPassKinds] = {}, no_slot = 0, stale = 0, processed = 0, dropped_slots = 0;
    uint64_t requests_sent = 0, copies_done = 0, sizes_differ = 0, out_of_range = 0, no_room = 0, no_status = 0;
    uint64_t arrays_changed = 0, cuts_recorded = 0, cuts_done = 0, sizes_done = 0, decodes_done = 0;
    uint64_t blas_built = 0, blas_triangles = 0;
    uint64_t groups_new = 0, groups_dropped = 0, checks = 0, check_skipped_touched = 0;
    uint64_t first_builds = 0, rebuilds = 0, rebuilds_done = 0, rebuilds_unchanged = 0;
    uint64_t meshes_finer = 0, meshes_coarser = 0, meshes_unexpected = 0, prefabs_rebuilt = 0, prefabs_reused = 0;
    uint64_t gpu_ns[kTimingKinds] = {}, gpu_blocks = 0;  // our GPU work by timestamps, per TimingKind
    uint64_t draws = 0, draw_triangles = 0, draws_no_room = 0, draw_inactive = 0, draw_bones_out = 0;
    uint64_t draw_geometry = 0;       // sections whose geometry ran (built or refit; a kept prop's does not)
    uint64_t draw_counters_read = 0;  // their counters read back: equals draw_geometry once all are back
    // Masks: rounds read back (those that claimed a material), materials captured by kind, rounds not planned for
    // want of pool slots or arena.
    uint64_t mask_rounds = 0, mask_rounds_claimed = 0, masks_masked = 0, masks_opaque = 0, masks_transparent = 0;
    uint64_t masks_no_room = 0;
    // Masked characters and props: sections drawn with their mask, masks copied, sections left opaque for want of a
    // pool slot or record.
    uint64_t draws_masked = 0, draw_masks_copied = 0, draw_masks_no_room = 0;
    // Sections kept across frames: built (new, rebuilt), refit, kept as they were, left out this frame for want of
    // the frame's build budget, dropped (not drawn for a while).
    uint64_t sections_built = 0, sections_refit = 0, sections_kept = 0, sections_waiting = 0, sections_dropped = 0;
    // The frame's scene: environment instances written, TLASes built; frames whose scene was asked for with no
    // environment instances of that frame, or whose table region the GPU still used.
    // Lists with characters or props submitted after their frame's sun's draw was recorded (left out of its scene).
    uint64_t scene_environments = 0, scene_tlases = 0, scene_no_globals = 0, scene_ring_busy = 0, late_draw_lists = 0;
  };
  Stats stats();

  // For tests.
  struct CutView {
    uint32_t mesh_count = 0, runs = 0, entries = 0, capacity = 0;
    uint32_t counters[4] = {};
  };
  // The generation in use: its cut, its soup (first triangle, triangle counts per mesh), its BLASes.
  bool CutOf(uint64_t fingerprint, CutView* view);
  bool SoupOf(uint64_t fingerprint, uint32_t* first, std::vector<uint32_t>* mesh_triangles);
  struct GroupView {
    uint32_t serial = 0, building = 0;  // the generations in use and being built (0: none)
    std::vector<std::pair<uint32_t, uint32_t>> prefabs;  // first and last mesh
    std::vector<uint64_t> blas;                          // per prefab the BLAS in use (0: none)
  };
  bool GroupOf(uint64_t fingerprint, GroupView* view);
  bool CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes);
  bool Ready(uint64_t fingerprint);  // a complete generation is in use
  size_t group_count();
  uint32_t status_words_in_use();
  // Bytes allocated (quarantined ranges included) in the copies, work, soup (triangles), BLAS and scratch buffers.
  void InUse(uint64_t bytes[5]);
  ID3D12Resource* copies() const { return copies_; }
  ID3D12Resource* work_buffer() const { return work_; }
  ID3D12Resource* soup() const { return soup_; }
  ID3D12Resource* soup_uv() const { return soup_uv_; }  // 12 bytes per soup triangle: its vertices' half2 UVs
  ID3D12Resource* masks() const { return masks_; }      // the mask pool
  ID3D12Resource* records() const { return records_; }  // the mesh records (uint2 each)
  ID3D12Resource* tlas() const { return tlas_; }        // the last check's TLAS
  ID3D12Resource* instances() const { return instances_; }  // the last check's TLAS instances, 64 bytes each
  // The pool slot of a masked character's or prop's mask (DrawRecord::section), ~0 when it has none.
  uint32_t DrawMaskSlot(uint64_t section) const {
    const auto it = draw_masks_.find(section);
    return it != draw_masks_.end() && it->second.copied != 0 ? it->second.slot : ~0u;
  }
  // The generation in use's first mesh record (kNoWord: none written).
  uint32_t RecordsOf(uint64_t fingerprint);
  // A group's mask table (in work_buffer(), survey::kMaskMaterials records) and the pool slots it holds.
  bool MasksOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* slots);
  uint32_t mask_slots_in_use() const { return static_cast<uint32_t>(mask_alloc_.in_use() / 256); }

 private:
  static constexpr uint32_t kSlots = 1024;              // records in flight
  static constexpr uint32_t kStatusBytes = 64 * 1024;   // status words at the start of the copies and work buffers
  static constexpr uint32_t kQuarantineFrames = 32;
  static constexpr uint64_t kReplacedFrames = 120;      // a replaced group unseen for this long is dropped
  static constexpr uint32_t kBulkBytes = 32u << 20;     // range readbacks in flight
  static constexpr uint32_t kNoWord = 0xFFFFFFFFu;
  static constexpr uint32_t kNotesPerWindow = 40;
  static constexpr uint32_t kQueryPairs = 4096;
  static constexpr uint32_t kTimingOffset = survey::kRecordBytes;  // in a record slot, past the survey record
  static constexpr uint32_t kMaxTimings = (survey::kRecordStride - kTimingOffset) / 16;

  struct Range {
    uint32_t offset = 0, bytes = 0;
  };
  // First fit over one buffer, 256-byte aligned; freed ranges wait kQuarantineFrames before reuse (a list recorded
  // earlier may still write or read them), unless the GPU is known to be done with them (FreeNow).
  class Allocator {
   public:
    void Reset(uint32_t start, uint32_t bytes) {
      total_ = bytes;
      free_ = {{start, bytes}};
      quarantine_.clear();
    }
    bool Allocate(uint32_t bytes, Range* range);
    void Free(const Range& range, uint64_t frame);
    void FreeNow(const Range& range);
    void Tick(uint64_t frame);
    uint64_t free_bytes() const;
    uint64_t in_use() const { return total_ - free_bytes(); }

   private:
    void Insert(const Range& range);
    uint64_t total_ = 0;
    std::vector<Range> free_;
    std::vector<std::pair<uint64_t, Range>> quarantine_;
  };
  // Status words (4 bytes) at the start of the copies or work buffer: one per request, taken when the request is
  // planned and given back once its outcome is known or it is dropped; reused after the quarantine with a new ticket.
  class StatusWords {
   public:
    void Reset(uint32_t words) {
      capacity_ = words;
      next_ = in_use_ = 0;
      free_.clear();
      quarantine_.clear();
    }
    bool Take(uint32_t* offset);                  // its byte offset
    void Give(uint32_t offset, uint64_t frame);   // kNoWord: nothing
    void Tick(uint64_t frame);
    uint32_t in_use() const { return in_use_; }

   private:
    uint32_t capacity_ = 0, next_ = 0, in_use_ = 0;
    std::vector<uint32_t> free_;
    std::vector<std::pair<uint64_t, uint32_t>> quarantine_;
  };
  struct CopyRequest {
    bool active = false, done = false;
    uint64_t planned = 0;  // frame
    uint32_t mask = 0, status_word = kNoWord, ticket = 0;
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
  struct Run {  // a mesh's cut (cut.hlsl's runs, the first entry left out)
    uint32_t meshlets = 0, root = 0, limit = 0;  // limit: float bits
    bool operator==(const Run&) const = default;
  };
  struct Generation {
    Generation() { size.status_word = decode.status_word = kNoWord; }
    Stage stage = Stage::kNone;
    uint32_t serial = 0;
    uint64_t started = 0, since = 0;  // frames: when it started, when it entered its stage
    Range runs, entries;   // the cut, in work_
    uint32_t cut_counters[4] = {};
    std::vector<Run> cut;          // per mesh, read back
    std::vector<uint8_t> changed;  // per mesh, a rebuild's: its cut differs from the generation in use
    survey::DecodeRequest size, decode;              // mode 0: not planned; status_word kNoWord once done
    Range mesh_triangles, entry_offsets, mesh_base;  // in work_
    std::vector<uint32_t> triangles, bases;          // per mesh (read back) and their prefix sums
    Range soup;                                      // in soup_, in triangles
    uint32_t decode_counters[4] = {};
    bool planned = false;  // the prefab states below are set
    std::vector<PrefabState> prefabs;
    std::vector<Range> blas;               // per prefab, its own (a reused one is the other generation's)
    std::vector<uint64_t> blas_addresses;  // per prefab (0: none)
    uint32_t unbuilt = 0, unrecorded = 0;  // prefabs wanted or recorded; wanted
    uint32_t cursor = 0;                   // no prefab before it is wanted
    // In use: per mesh its record for ray queries (mesh_records.hlsl), in records_, written with the group's masks
    // of version records_masks (kNoWord: not written yet).
    Range records;
    uint32_t records_masks = kNoWord;
  };
  struct Group {
    uint64_t fingerprint = 0;
    uint64_t first_frame = 0, last_frame = 0, replaced_frame = 0;
    uint32_t global = 0xFFFFFFFFu;
    bool seen[kPassKinds] = {};
    uint32_t counts[kPassKinds][5] = {};
    float origin[3] = {};
    bool has_origin = false, logged = false;
    uint64_t mips_hash = 0;           // the culling survey's latest
    uint64_t copied_mips_hash = 0;    // the mips the latest copy holds
    uint64_t mips_changed_frame = 0;  // when they first differed (0: they do not)
    uint64_t rebuild_frame = 0;       // when the last generation started
    CopyRequest copy[kPassKinds];     // culling, LOD, meshlet
    Range copies[kPassKinds][5];      // in copies_ (array 0 = control points)
    // Prefabs (PrimitiveInfos +0 first mesh, +4 last mesh), read back once.
    bool prefabs_requested = false, prefabs_known = false;
    std::vector<std::pair<uint32_t, uint32_t>> prefabs;
    Generation active, next;  // in use (kComplete, or kNone before the first is done); being built
    // Masks (the masked prepass, game_survey.hlsl "Masks"): a table of survey::kMaskMaterials records in work_ (zeroed
    // in the list of its first round), the pool slots its masked materials hold, the round in flight.
    Range mask_table;
    std::vector<uint32_t> mask_slots;
    uint64_t masked_frame = 0;      // the last masked prepass survey that found it
    uint64_t mask_round_frame = 0;  // when the last round was read back, and what it claimed
    uint32_t mask_round_claims = 0;
    uint32_t masks_version = 0;     // rounds that captured a mask
    struct MaskRound {
      bool active = false;
      uint32_t status_word = kNoWord, ticket = 0, first_slot = 0;
      Range list;  // in work_
    } mask_round;
  };
  enum class SlotState : uint8_t { kFree, kRecorded, kSubmitted, kInFlight };
  enum class Purpose : uint8_t { kSurvey, kCut, kBlas, kCheck, kDraws, kScene };  // kScene: only its timings
  struct Bulk {
    enum class What : uint8_t { kPrefabs, kTriangles, kRuns, kImage, kDrawCounters, kMaskList } what = What::kPrefabs;
    uint64_t fingerprint = 0;
    uint32_t serial = 0;         // triangles and runs: the generation
    uint32_t source_offset = 0;  // the source range's offset when recorded (it must still be the group's)
    Range readback;              // in bulk_
  };
  struct BlasBuild {
    uint64_t fingerprint = 0;
    uint32_t serial = 0, prefab = 0;
  };
  struct Slot {
    SlotState state = SlotState::kFree;
    Purpose purpose = Purpose::kSurvey;
    PassKind kind = PassKind::kNone;
    uint64_t fingerprint = 0;  // cut slots: the group and generation
    uint32_t serial = 0;
    // survey slots: the requests that went in, in order (group, ticket: an outcome counts only for the request it
    // was recorded for)
    std::vector<std::pair<uint64_t, uint32_t>> requests;
    std::vector<Bulk> bulk;
    std::vector<BlasBuild> builds;  // BLAS slots
    std::vector<Range> scratch;     // BLAS slots: given back once the builds are done
    std::vector<uint64_t> sections;  // draw slots: the sections whose BLASes the list builds
    uint32_t check_groups = 0, check_instances = 0, check_draw_instances = 0, samples_x = 0, samples_y = 0;
    std::vector<uint8_t> timing_kinds;  // the list's timestamp pairs resolved into this record (its first)
    uint64_t frame = 0;
    ID3D12CommandQueue* queue = nullptr;
    uint64_t fence_value = 0;
  };
  struct Queue {
    ID3D12Fence* fence = nullptr;
    uint64_t value = 0, frequency = 0;  // frequency: of its timestamps
    std::vector<uint32_t> submitted;    // slots since the last signal
  };

  void Enter(Generation& n, Stage stage) {
    n.stage = stage;
    n.since = frame_;
  }
  uint32_t AllocateSlot(Purpose purpose);  // under mutex_; kSlots when none is free
  void Use(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, ListWork::State* state, ListWork::State wanted);
  uint32_t Ticket();
  uint32_t BeginTiming(ID3D12GraphicsCommandList* list);  // the pair's first query
  void EndTiming(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t query, uint8_t kind);  // kNoWord: none
  void Note(const std::string& line);
  void Process(uint32_t slot);
  void ProcessSurvey(Slot& s, const survey::SurveyRecord& record);
  void ProcessCut(uint32_t slot, Slot& s, const uint8_t* bytes);
  void ProcessBlas(Slot& s);
  void ProcessCheck(uint32_t slot, Slot& s, const uint8_t* bytes);
  void ProcessBulk(Slot& s, const survey::SurveyRecord* record);
  bool PlanCopy(Group& g, PassKind kind, uint32_t mask);
  void CancelCopy(CopyRequest& r);
  void StartGeneration(Group& g);
  void FreeGeneration(Generation& n);  // its own ranges and status words
  void Swap(Group& g);                 // the generation being built is complete: it replaces the one in use
  void Drop(Group& g);
  void Advance(Group& g);  // plans the building generation's next request once the previous one is done
  void PlanPrefabs(Group& g);
  void PlanRebuilds();
  void RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work);
  void RecordBlas(ID3D12GraphicsCommandList* list, ListWork* work);
  void RecordSample(ID3D12GraphicsCommandList* list, ListWork* work);
  void ProcessDraws(ID3D12GraphicsCommandList* list, ListWork* work);
  void DropSections();  // sections not drawn for kSectionUnseenFrames
  void RecordMasks(ID3D12GraphicsCommandList* list, ListWork* work);
  void RecordRecords(ID3D12GraphicsCommandList* list, ListWork* work);  // the generations in use whose records are due
  // A round's list read back (`list` its bytes) or dropped (null): the slots of masked materials stay the group's.
  void EndMaskRound(Group& g, const uint8_t* list);
  void FreeMasks(Group& g);  // the table, the slots and a round in flight (after the quarantine)
  void RecordCheckList(ID3D12CommandQueue* queue);
  bool AddBulk(uint32_t slot, Bulk::What what, uint64_t fingerprint, uint32_t serial, const Range& source);
  void UpdateWants();

  mutable std::mutex mutex_;
  ID3D12Device* device_ = nullptr;
  ID3D12Device5* device5_ = nullptr;
  Settings settings_;
  ID3D12Resource* copies_ = nullptr;
  ID3D12Resource* work_ = nullptr;
  ID3D12Resource* soup_ = nullptr;
  ID3D12Resource* soup_uv_ = nullptr;
  ID3D12Resource* masks_ = nullptr;  // the mask pool: settings_.mask_slots slots of survey::kMaskSlotBytes
  ID3D12Resource* records_ = nullptr;  // mesh records: kRecords of 8 bytes
  static constexpr uint32_t kRecords = 1u << 20;  // an instance's ID (24 bits) holds a record index
  ID3D12Resource* blas_ = nullptr;
  ID3D12Resource* scratch_ = nullptr;
  ID3D12Resource* instances_ = nullptr;
  ID3D12Resource* tlas_ = nullptr;
  ID3D12Resource* tlas_scratch_ = nullptr;
  ID3D12Resource* survey_ = nullptr;
  ID3D12Resource* readback_ = nullptr;
  uint8_t* readback_bytes_ = nullptr;
  ID3D12Resource* bulk_ = nullptr;
  uint8_t* bulk_bytes_ = nullptr;
  ID3D12Resource* upload_ = nullptr;  // requests, kMaxRequests per slot
  uint8_t* upload_bytes_ = nullptr;
  ID3D12Resource* tables_ = nullptr;  // BLAS address tables for the check's instance pass, two halves
  ID3D12QueryHeap* timestamps_ = nullptr;  // pairs, a ring
  uint32_t next_query_ = 0;
  uint8_t* tables_bytes_ = nullptr;
  uint32_t tables_half_ = 0;
  ID3D12DescriptorHeap* heap_ = nullptr;  // the depth's SRV for the check (a ring)
  uint32_t heap_next_ = 0;
  UINT heap_increment_ = 0;
  ID3D12RootSignature* instance_root_ = nullptr;
  ID3D12PipelineState* instance_pso_ = nullptr;
  ID3D12RootSignature* check_root_ = nullptr;
  ID3D12PipelineState* check_clear_ = nullptr;
  ID3D12PipelineState* check_pso_ = nullptr;
  ID3D12PipelineState* check_sample_ = nullptr;
  // The check: its samples, View rows and origin (written at a base pass close, read at the present), our own list.
  static constexpr uint32_t kFrameViewBytes = 4352;  // View rows 0-159 at 0, the origin at 4096, then the samples
  static constexpr uint32_t kCheckAllocators = 3;
  // Characters' and props' instances: each list's in a block of a ring (kMaxDrawInstances at most a list), taken by
  // its frame's scene and check once the list is submitted (docs/plan.md, "Stage 2 in game": frames by submission).
  static constexpr uint32_t kMaxDrawsPerList = 4096, kMaxDrawInstances = 8192, kDrawRing = 8 * kMaxDrawInstances;
  ID3D12Resource* draw_instances_ = nullptr;
  uint32_t draw_ring_next_ = 0;
  uint64_t draw_ring_lap_ = 0;  // the frame the ring last wrapped in
  struct DrawBlock {
    uint32_t first = 0, count = 0;
  };
  std::vector<DrawBlock> frame_draws_;  // the blocks of the lists submitted since the last present
  uint32_t last_check_instances_ = 0;  // in the last check's TLAS (for the log)
  std::unordered_map<uint64_t, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO> draw_prebuilds_;  // by triangles
  // Masked sections' masks in the pool: per section its slot and the frame it was last copied (copied again every
  // kDrawMaskRefresh frames: the game streams finer mips in by replacing the texture).
  struct DrawMask {
    uint32_t slot = 0;
    uint64_t copied = 0;
  };
  std::unordered_map<uint64_t, DrawMask> draw_masks_;
  static constexpr uint64_t kDrawMaskRefresh = 600;
  static constexpr uint32_t kMaxDrawMasks = 512, kDrawMaskCopiesPerList = 8;
  // A character's or prop's section kept across frames (stage 2): its triangles in our soup and its BLAS. A prop's are
  // built once, and again every kPropRefreshFrames (the game's buffer range may come to hold another mesh); a
  // character is skinned again and its BLAS refit every frame, built again every character_rebuild_frames. Keyed by
  // the draw's section (its index range), for a character also by how many times that range was drawn before it in
  // the frame (two characters of one mesh, each in its own pose).
  struct Section {
    bool skinned = false;
    bool opaque = true;     // its BLAS was built opaque (no mask then)
    uint32_t triangles = 0;
    Range soup, blas;       // soup in triangles
    Range record;           // a masked section's mesh record (a 256-byte piece of records_)
    uint64_t built = 0;     // the frame it was last built (0: never)
    uint64_t rebuild = 0;   // the frame from which it is due to be built again
    uint64_t last = 0;      // the frame it was last drawn
  };
  std::unordered_map<uint64_t, Section> sections_;
  // Per frame (its View constant buffer and that View's frame index: an upload ring's address comes back in later
  // frames): how many times each section range was drawn so far, a character's occurrence. The last few frames (lists
  // of two frames may close interleaved).
  struct Occurrences {
    D3D12_GPU_VIRTUAL_ADDRESS view = 0;
    uint64_t frame = 0;  // the View's StateFrameIndex; when it was not read, our frame with the top bit set
    std::unordered_map<uint64_t, uint32_t> counts;
  };
  std::vector<Occurrences> occurrence_views_;
  static constexpr uint64_t kPropRefreshFrames = 600, kSectionUnseenFrames = 120;
  // The frame's scene: per frame the environment's instances (written at its first base pass close) and then its
  // characters' and props' (copied after them at the sun's draw) in a region of scene_instances_, its TLAS in
  // scene_tlas_; the BLAS tables the CPU writes for the instance pass in a region of scene_tables_, reused only once
  // scene_fence_ (signalled with the frame + 1 at each present) says the GPU is done with the frame that wrote it.
  static constexpr uint32_t kSceneRegions = 2, kSceneTableRegions = 6;
  ID3D12Resource* scene_instances_ = nullptr;
  ID3D12Resource* scene_tables_ = nullptr;
  uint8_t* scene_tables_bytes_ = nullptr;
  ID3D12Resource* scene_tlas_[kSceneRegions] = {};
  ID3D12Resource* scene_tlas_scratch_ = nullptr;
  ID3D12Fence* scene_fence_ = nullptr;
  uint64_t scene_table_done_[kSceneTableRegions] = {};  // the fence value that frees the region (0: free)
  uint32_t scene_capacity_ = 0;                         // instances per scene region
  uint64_t sun_frame_ = ~0ull;  // the frame whose scene was last built (at its sun's draw)
  uint32_t sun_slot_ = 0, sun_total_ = 0;  // its region and TLAS, its instances
  D3D12_GPU_VIRTUAL_ADDRESS env_globals_ = 0;  // the $Globals of the last base pass list submitted
  struct PendingCheck {
    bool sampled = false;
    uint64_t frame = 0;
    uint32_t samples_x = 0, samples_y = 0, step = 1;
  };
  ID3D12Resource* check_frame_ = nullptr;
  uint32_t check_frame_bytes_ = 0;
  PendingCheck pending_check_;
  ID3D12CommandAllocator* check_allocators_[kCheckAllocators] = {};
  ID3D12GraphicsCommandList4* check_list_ = nullptr;
  ID3D12CommandQueue* check_allocator_queues_[kCheckAllocators] = {};
  uint64_t check_allocator_values_[kCheckAllocators] = {};
  uint32_t check_allocator_next_ = 0;
  uint32_t copies_bytes_ = 0, work_bytes_ = 0, soup_triangles_ = 0;
  uint64_t blas_bytes_ = 0, scratch_bytes_ = 0;
  uint64_t tlas_size_ = 0, tlas_scratch_size_ = 0;
  Allocator copies_alloc_, work_alloc_, soup_alloc_, blas_alloc_, scratch_alloc_, bulk_alloc_;
  Allocator mask_alloc_;  // pool slots, 256 "bytes" each: rounds take kMaskClaims in one piece and give back each
  Allocator records_alloc_;
  ID3D12RootSignature* records_root_ = nullptr;
  ID3D12PipelineState* records_pso_ = nullptr;
  static constexpr uint32_t kMaskRoundsPerClose = 4;
  static constexpr uint64_t kMaskSeenFrames = 300;   // a group gets rounds while a masked prepass found it this lately
  static constexpr uint64_t kMaskRoundFrames = 10;   // after a round that claimed something
  static constexpr uint64_t kMaskIdleFrames = 120;   // after one that claimed nothing
  StatusWords copy_words_, work_words_;
  uint32_t next_ticket_ = 1, next_serial_ = 1;
  std::vector<Slot> slots_;
  uint32_t next_slot_ = 0;
  std::unordered_map<ID3D12CommandQueue*, Queue> queues_;
  std::unordered_map<uint64_t, Group> groups_;
  std::unordered_map<uint32_t, uint64_t> globals_;  // global slot -> the group last seen there
  uint64_t frame_ = 0;
  uint32_t builds_this_frame_ = 0, most_builds_ = 0;  // most_builds_: in a frame of this log window
  uint64_t triangles_this_frame_ = 0;
  std::atomic<bool> wants_[kPassKinds] = {};
  std::atomic<bool> check_wanted_{false};
  std::atomic<bool> draws_wanted_{false};
  std::atomic<bool> scene_on_{true};
  bool base_surveys_ = true;  // the next closes survey their base pass dispatches (else only their depth is kept)
  bool masked_surveys_ = true;  // the next closes survey their masked prepass dispatches (rounds due, or every)
  bool check_recorded_ = false;  // one check in flight at a time (sampled, or recorded at the present)
  Stats stats_, reported_;
  uint64_t reported_frame_ = 0;
  std::vector<std::string> notes_;
  uint32_t notes_dropped_ = 0;
  std::vector<CheckResult> checks_;
};

}  // namespace ff7rt::capture
