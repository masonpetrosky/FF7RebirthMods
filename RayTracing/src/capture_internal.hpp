// What the capture manager's source files share (capture_manager.cpp, capture_environment.cpp, capture_draws.cpp,
// capture_scene.cpp): small helpers and constants. Not for other files.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "capture_manager.hpp"
#include "cut_history.hpp"
#include "decode_batches.hpp"
#include "flat_table.hpp"
#include "group_instances.h"
#include "meshlet_layout.h"
#include "pass_times.hpp"
#include "survey.hpp"

namespace ff7rt::capture::internal {

inline int Index(PassKind kind) {
  return static_cast<int>(kind);
}
inline constexpr int kC = static_cast<int>(PassKind::kCulling), kL = static_cast<int>(PassKind::kLod),
                     kM = static_cast<int>(PassKind::kMeshlet), kB = static_cast<int>(PassKind::kBase),
                     kS = static_cast<int>(PassKind::kShadowMesh);

// The arrays each chain kind copies (bit a; 0 = the control points, taken from the culling pass only).
inline uint32_t CopyMask(PassKind kind) {
  switch (kind) {
    case PassKind::kCulling:
      return 0b1111;  // control points, primitive infos, mesh infos, resident mips
    case PassKind::kLod:
      return 0b110;  // LOD groups, hierarchy nodes
    case PassKind::kMeshlet:
      return 0b110;  // cull data, group indices
    default:
      return 0;
  }
}
inline constexpr uint32_t kMipsMask = 0b1000;

inline D3D12_RESOURCE_STATES Native(ListWork::State s) {
  switch (s) {
    case ListWork::State::kUav:
      return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case ListWork::State::kRead:
      return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    case ListWork::State::kReadPixel:
      return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    case ListWork::State::kCopySource:
      return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case ListWork::State::kCopyDest:
      return D3D12_RESOURCE_STATE_COPY_DEST;
    default:
      return D3D12_RESOURCE_STATE_COMMON;
  }
}

inline std::string Hex(uint64_t v) {
  char text[24];
  snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
  return text;
}

inline uint32_t Bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

inline float Float(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

inline constexpr uint32_t kMaxWatches = DecodeBatches::kCount * survey::kMaxRequests;
inline constexpr uint32_t kRequestRegion = survey::kWatchOffset + kMaxWatches * sizeof(survey::ResidencyWatch);
static_assert(kRequestRegion >= survey::kDecodeRequestBytes);
inline constexpr uint32_t kTableHalf = 1u << 20;  // a scene's BLAS address tables: one region of scene_tables_
inline constexpr uint32_t kHeapSlots = 64;

// Adds the time from its making to its end to a total, in nanoseconds.
struct CpuTimer {
  explicit CpuTimer(uint64_t* total) : total(total) {}
  ~CpuTimer() {
    *total += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
  }
  uint64_t* total;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};

}  // namespace ff7rt::capture::internal

namespace ff7rt::capture {

struct Manager::Impl {
  using TimingKind = Manager::TimingKind;
  using CpuKind = Manager::CpuKind;
  using enum TimingKind;
  using enum CpuKind;
  using SceneView = Manager::SceneView;
  using Stats = Manager::Stats;
  using CutView = Manager::CutView;
  using GroupView = Manager::GroupView;
  using FitJudgement = Manager::FitJudgement;
  using PropView = Manager::PropView;
  using SceneCounts = Manager::SceneCounts;
  using ListBlock = Manager::ListBlock;
  using NamedBuffer = Manager::NamedBuffer;
  static constexpr uint32_t kSceneDrawSlots = Manager::kSceneDrawSlots;

  bool Initialize(ID3D12Device* device, const Settings& settings, std::string* error);
  void Shutdown();
  bool AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game);
  void AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                      const DepthInfo& depth);
  void AtMaskedDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);
  void AtAlbedoDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);
  bool ReplayKept(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12DescriptorHeap* const* heaps, size_t count);
  void DropKept(ListWork* work);
  // The surveys and captures of the list's kept mesh pass dispatches, which then are kept no longer: with `heaps`
  // (those the game has bound, before a compute dispatch of its own) only the dispatches of those heaps, the others
  // dropped; without (the close) each with its own heap bound. True when anything was recorded.
  bool RecordKept(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12DescriptorHeap* const* heaps, size_t count);
  void AtClose(ID3D12GraphicsCommandList* list, ListWork* work);
  void ReturnToCommon(ID3D12GraphicsCommandList* list, ListWork* work);
  void AtExecute(ID3D12CommandQueue* queue, ListWork* work);
  void AtReset(ListWork* work);
  void AtPresent(const float* to_sun);
  void AlphaLimits(uint32_t limits[3]) const {
    limits[0] = kRecords;
    limits[1] = soup_triangles_;
    limits[2] = mask_slots_;
  }
  bool AtLightDraw(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view, uint64_t view_key,
                   SceneView* scene, std::string* why, TimingKind pass, ID3D12DescriptorHeap* bound_heap);
  bool AtGiPass(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view, uint64_t view_key,
                SceneView* scene, std::string* why, ID3D12DescriptorHeap* bound_heap);
  void NextPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind next);
  void BeginPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind kind);
  void AtPassDone(ID3D12GraphicsCommandList* list, ListWork* work);
  std::vector<std::string> Report();
  std::vector<CheckResult> TakeChecks();
  Stats stats();
  bool CutOf(uint64_t fingerprint, CutView* view);
  bool SoupOf(uint64_t fingerprint, std::vector<uint32_t>* mesh_first, std::vector<uint32_t>* mesh_triangles);
  bool GroupOf(uint64_t fingerprint, GroupView* view);
  void NoteFit(const FitJudgement& judgement);
  uint32_t NoteCut();
  void NoteShot(uint32_t view_frame);
  void NoteCutGoesOn();
  uint32_t absent_groups();
  bool CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes);
  bool Ready(uint64_t fingerprint);
  size_t group_count();
  uint32_t kept_groups();
  void SetKeep(uint32_t unseen_frames, uint32_t free_percent);
  void SetCoarsenFrames(uint32_t frames);
  void SetLeastSize(uint32_t percent);
  uint32_t status_words_in_use();
  void InUse(uint64_t bytes[5]);
  std::vector<uint32_t> SectionSlots();
  bool SceneOf(uint64_t view_key, SceneCounts* counts) {
    std::lock_guard lock(mutex_);
    bool found = false;
    uint64_t newest = 0;
    for (uint32_t r = 0; r < kSceneRegions; ++r) {
      const Scene& sc = scenes_[r];
      if (sc.view_key != view_key || !sc.filled || (found && sc.built < newest)) continue;
      *counts = {r * scene_capacity_, sc.environment, sc.draws};
      newest = sc.built;
      found = true;
    }
    return found;
  }
  uint32_t BoneRowsOf(uint64_t section) {
    std::lock_guard lock(mutex_);
    const auto it = bone_rows_.find(section);
    return it != bone_rows_.end() ? it->second : 0;
  }
  ListBlock KeptBlock(uint64_t serial) {
    std::lock_guard lock(mutex_);
    ListBlock found;
    for (const DrawBlock& b : draw_blocks_)
      if (serial != 0 && b.serial == serial) found = {b.first, b.count};
    return found;
  }
  bool PropOf(uint64_t section, PropView* view) {
    std::lock_guard lock(mutex_);
    const auto it = sections_.find(section);
    if (it == sections_.end() || it->second.skinned || it->second.built == 0) return false;
    const Section& s = it->second;
    *view = {s.opaque, s.uv_triangles == s.triangles, s.triangles, s.soup.offset, s.record.offset / 8};
    return true;
  }
  uint32_t DrawMaskSlot(uint64_t section) const {
    const auto it = draw_masks_.find(section);
    return it != draw_masks_.end() && it->second.copied != 0 ? it->second.slot : ~0u;
  }
  uint32_t RecordsOf(uint64_t fingerprint);
  bool MasksOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* slots);
  bool AlbedoOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* tiles);
  uint32_t capture_rounds_in_flight();
  uint32_t compactions_left();
  std::vector<NamedBuffer> NamedBuffers() const;
  std::string DescribeAddress(D3D12_GPU_VIRTUAL_ADDRESS va);
  std::string DecodeCheckpoints() const;
  bool CastsNow(bool casts, bool skinned) const {
    return casts || (skinned && noncaster_skinned_cast_.load(std::memory_order_relaxed) &&
                     noncaster_skinned_wanted_.load(std::memory_order_relaxed));
  }
  bool TakesDraw(bool casts, bool skinned) const {
    return casts || noncasters_wanted_.load(std::memory_order_relaxed) || EveryFrame(skinned);
  }
  bool EveryFrame(bool skinned) const {
    return (skinned ? noncaster_skinned_wanted_ : noncaster_props_wanted_).load(std::memory_order_relaxed);
  }

  static constexpr uint32_t kSlots = 1024;             // records in flight
  static constexpr uint32_t kStatusBytes = 64 * 1024;  // status words at the start of the copies and work buffers
  static constexpr uint32_t kQuarantineFrames = 32;
  static constexpr uint64_t kReplacedFrames = 120;   // a replaced group unseen for this long is dropped
  static constexpr uint32_t kBulkBytes = 32u << 20;  // range readbacks in flight
  static constexpr uint32_t kNoWord = 0xFFFFFFFFu;
  static constexpr uint32_t kNotesPerWindow = 40;
  static constexpr uint32_t kQueryPairs = 4096;
  static constexpr uint32_t kTimingOffset = survey::kRecordBytes;  // in a record slot, past the survey record
  static constexpr uint32_t kMaxTimings = (survey::kRecordStride - kTimingOffset) / 16;

  // A list may still run after the usual quarantine. Only hold allocations it could have seen, so that
  // one old list cannot stop newer allocations being recycled.
  struct Retirement {
    uint64_t frame;
    std::vector<uint64_t> pending;
    bool CanReuse(uint64_t taken, uint64_t freed) const;
  };
  struct Range {
    uint32_t offset = 0, bytes = 0;
    uint64_t taken = 0;  // earliest frame it could have been used (0 for ranges reconstructed from slot numbers)
  };
  // First fit over one buffer, 256-byte aligned; freed ranges wait at least kQuarantineFrames before reuse (a list
  // recorded earlier may still write or read them), unless the GPU is known to be done with them (FreeNow).
  class Allocator {
   public:
    void Reset(uint32_t start, uint32_t bytes) {
      total_ = bytes;
      free_ = {{start, bytes}};
      frame_ = 0;
      quarantine_.clear();
    }
    bool Allocate(uint32_t bytes, Range* range);
    // Mask and albedo rounds can use a shorter span when the pool is fragmented.
    bool AllocateSlots(uint32_t limit, Range* range);
    void Free(const Range& range, uint64_t frame);
    void FreeNow(const Range& range);
    void Tick(const Retirement& retirement);
    uint64_t free_bytes() const;
    uint32_t longest_free() const;  // one unbroken range
    uint64_t in_use() const { return total_ - free_bytes(); }
    uint64_t total() const { return total_; }

   private:
    uint64_t frame_ = 0;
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
      taken_.resize(words);
      next_ = in_use_ = 0;
      free_.clear();
      frame_ = 0;
      quarantine_.clear();
    }
    bool Take(uint32_t* offset);                 // its byte offset
    void Give(uint32_t offset, uint64_t frame);  // kNoWord: nothing
    void Tick(const Retirement& retirement);
    uint32_t in_use() const { return in_use_; }

   private:
    uint64_t frame_ = 0;
    uint32_t capacity_ = 0, next_ = 0, in_use_ = 0;
    std::vector<uint32_t> free_;
    std::vector<uint64_t> taken_;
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
  struct Run {                                   // a mesh's cut (cut.hlsl's runs, the first entry left out)
    uint32_t meshlets = 0, root = 0, limit = 0;  // limit: float bits
    bool operator==(const Run&) const = default;
  };
  struct Generation {
    Generation() { size.status_word = decode.status_word = kNoWord; }
    Stage stage = Stage::kNone;
    uint32_t serial = 0;
    uint64_t started = 0, since = 0;  // frames: when it started, when it entered its stage
    uint64_t guarded_frame = ~0ull;   // one culling watch even when several passes can take the decode
    uint64_t cut_frame = 0;           // when the cut was read back, including any wait for Size
    Range runs, entries;              // the cut, in work_
    uint32_t cut_counters[4] = {};
    std::vector<Run> cut;                // per mesh, read back
    std::vector<uint8_t> changed;        // per mesh, a rebuild's: its cut differs from the generation in use
    bool moved = false;                  // the resident mips changed since its copy, with nothing lost that it takes
    survey::DecodeRequest size, decode;  // mode 0: not planned; status_word kNoWord once done
    Range mesh_triangles, entry_offsets, mesh_base, uv_stage;  // in work_
    Range wind_indices;  // three compact vertex indices per triangle, in this generation's BLAS order
    bool wind_mapped = false;
    std::vector<uint32_t> triangles, bases;  // per mesh (read back) and their prefix sums
    std::vector<Range> soup;           // in soup_, in triangles: the pieces of decode.soup, which says what lies where
    uint32_t decode_counters[6] = {};  // decode_core.hlsli's, of the dispatch that ran the decode
    bool planned = false;              // the prefab states below are set
    std::vector<PrefabState> prefabs;
    std::vector<Range> blas;               // per prefab, its own (a reused one is the other generation's)
    std::vector<uint64_t> blas_addresses;  // per prefab (0: none)
    // Per prefab with a BLAS of its own: what a compacted copy of it takes (0: not known yet, nothing to gain, or its
    // copy under way or in use), and how many are not 0 (RecordCompaction).
    std::vector<uint32_t> compact;
    uint32_t to_compact = 0;
    uint32_t unbuilt = 0, unrecorded = 0;  // prefabs wanted or recorded; wanted
    uint32_t cursor = 0;                   // no prefab before it is wanted
    // In use: per mesh its record for ray queries (mesh_records.hlsl), in records_ (and its albedo record in
    // albedo_records_), written with the group's masks of version records_masks (kNoWord: not written yet) and its
    // albedo of version records_albedo.
    Range records;
    uint32_t records_masks = kNoWord, records_albedo = kNoWord;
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
    CopyRequest copy[kPassKinds];  // culling, LOD, meshlet
    Range copies[kPassKinds][5];   // in copies_ (array 0 = control points)
    // Prefabs (PrimitiveInfos +0 first mesh, +4 last mesh), read back once, and whether any has the LOD hierarchy
    // (+12 bit 1; a group with none is never seen by the LOD pass: its meshes are flat, capture_cut.hlsl).
    bool prefabs_requested = false, prefabs_known = false, lod_prefabs = true;
    std::vector<std::pair<uint32_t, uint32_t>> prefabs;
    std::vector<std::array<float, 4>> spheres;  // their bounding spheres (+96): centre in the prefab's space, radius
    // The least size on screen its culling passes keep, the least of them (survey::SurveyRecord; 0: none read yet).
    float least_size = 0;
    Generation active, next;  // in use (kComplete, or kNone before the first is done); being built
    // Captures of its materials through the game's own tables (game_survey.hlsl): its masks at the masked prepass
    // ("Masks"), its base colour and metallic at the base pass ("Albedo", stage 4). Each a table of records in work_
    // (zeroed in the list of its first round), the pool slots its materials hold, the round in flight. The game
    // records a pass in several parallel lists and a round runs in one (its claims, copies and readback in order):
    // each goes to the list that closes `target`-th in its frame among those with dispatches of its pass, and one
    // that claims nothing moves the next to the following list (session 30: rounds in the first list alone never
    // reached the materials the other seven drew).
    struct Capture {
      Range table;
      std::vector<uint32_t> slots;
      std::vector<uint32_t> replaced;  // old masks still addressed by the active mesh records
      uint64_t seen_frame = 0;         // the last survey of its pass that found the group
      uint64_t next_round = 0;         // the frame its next round is due (Manager::EndRound)
      uint32_t target = 0;             // the list (in close order) its next round goes to, modulo the lists in a frame
      uint32_t empty_rounds = 0;       // rounds in a row that claimed nothing
      uint32_t version = 0;            // rounds that captured something
      struct Round {
        bool active = false;
        uint32_t status_word = kNoWord, ticket = 0, first_slot = 0, capacity = 0;
        Range list;  // in work_
      } round;
    };
    Capture masks, albedo;
  };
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
    Range readback;              // in bulk_
  };
  struct BlasBuild {
    uint64_t fingerprint = 0;
    uint32_t serial = 0, prefab = 0;
  };
  struct Compaction {  // a prefab's BLAS copied into less room
    uint64_t fingerprint = 0;
    uint32_t prefab = 0;
    Range from, to;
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
    uint32_t mesh_view = kNoWord;
    std::vector<uint32_t> mesh_builds;  // entries not visible until this list completes
    std::vector<Range> scratch;         // BLAS slots: given back once the builds are done
    std::vector<uint64_t> sections;     // draw slots: the sections whose BLASes the list builds
    std::vector<uint64_t> characters;   // and the characters (build 3 (5d))
    // Draw slots: per geometry pass, in the order of its counters, the mesh section (DrawRecord::section) of a
    // character's (its bone rows are learned from them), 0 for a prop's; and its section's key (build 3 (7): the
    // guard's notes name it). The batch's kind (DrawPath) for those notes.
    std::vector<uint64_t> bone_sections;
    std::vector<uint64_t> geometry_keys;
    std::vector<uint64_t> judged;  // ... and the copy of its mask its triangles are judged by (CutOutSection; 0: none)
    uint8_t draw_path = 0;
    // Scene slots: its environment's groups in the order of its table (their fingerprints), their control points,
    // the scene's serial and the shot it was built in (ReadEnvironment).
    std::vector<uint64_t> scene_groups;
    uint32_t scene_points = 0, scene_room = 0, scene_serial = 0, scene_shot = 0;
    uint32_t pose_region = 0xFFFFFFFFu, pose_generation = 0;
    bool pose_refit = false;
    // Check slots (build 3 (7)): what the scene it traced holds, to name the instances behind a failed check: its
    // serial (its layout in layouts_), then per character and prop slot what the draw ring held.
    uint32_t check_serial = 0;
    std::vector<RingInfo> check_ring;
    uint64_t use = 0;                     // which allocation of the slot (a slot index alone outlives its use)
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
    ID3D12Fence* fence = nullptr;
    uint64_t completed = 0;             // one snapshot per present for all slots of this queue
    uint64_t value = 0, frequency = 0;  // frequency: of its timestamps
    std::vector<uint32_t> submitted;    // slots since the last signal
  };

  void Enter(Generation& n, Stage stage) {
    n.stage = stage;
    n.since = frame_;
  }
  uint32_t AllocateSlot(Purpose purpose);  // under mutex_; kSlots when none is free
  static void Use(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, ListWork::State* state,
                  ListWork::State wanted);
  uint32_t Ticket();
  uint32_t BeginTiming(ID3D12GraphicsCommandList* list);  // the pair's first query
  void EndTiming(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t query, uint8_t kind);  // kNoWord: none
  void Note(const std::string& line);
  void Process(uint32_t slot);
  void ProcessSurvey(Slot& s, const survey::SurveyRecord& record);
  void ProcessCut(uint32_t slot, Slot& s, const uint8_t* bytes);
  void ProcessBlas(Slot& s, const uint8_t* bytes);
  void FinishCompactions(Slot& s, bool ran);
  void ProcessCheck(uint32_t slot, Slot& s, const uint8_t* bytes);
  void NameBefore(const CheckResult& c);  // the meshes a check's image shows before the drawn surface
  void ProcessBulk(Slot& s, const survey::SurveyRecord* record);
  bool PlanCopy(Group& g, PassKind kind, uint32_t mask);
  void CancelCopy(CopyRequest& r);
  void StartGeneration(Group& g);
  void ResidencyLost(Group& g, uint32_t meshes, bool missing_survey = false);
  bool Found(const Group& g, int kind) const {  // by a late survey of a pass
    return DecodeBatches::Recent(frame_, g.found_frame[kind], settings_.survey_every, kSurveyReadFrames);
  }
  void FreeGeneration(Generation& n);  // its own ranges and status words
  void Swap(Group& g);                 // the generation being built is complete: it replaces the one in use
  void Drop(Group& g);
  // Build 50: a group's work found no room for `bytes` in a buffer of `room` (counted; a kept group goes at the next
  // present, unless the buffer is too small for it whoever goes).
  void NoRoom(const char* buffer, uint64_t bytes, uint64_t room) {
    ++stats_.no_room;
    short_of_room_ = short_of_room_ || bytes <= room;
    refused_ = buffer;
    refused_bytes_ = bytes;
  }
  // Room in the soup for a group's meshes of so many triangles each (`total` in all), with `leave` more free beside
  // it: an unbroken piece, or where none is long enough the longest free ones in turn, each mesh whole in one. False:
  // there is none, and none is taken.
  bool TakeSoup(const std::vector<uint32_t>& triangles, uint64_t total, uint64_t leave, std::vector<Range>* taken,
                survey::SoupMap* map);
  // Whether memory runs short for kept groups: a buffer a generation holds has under keep_free_percent free, or a
  // group's work waited for room since the last present.
  bool MemoryShort() const;
  // Drops the groups whose global slot shows another group: those with nothing in use kReplacedFrames after, the
  // kept ones as Settings::keep_unseen_frames says (build 50).
  void DropReplaced();
  void Advance(Group& g);  // plans the building generation's next request once the previous one is done
  void PlanPrefabs(Group& g);
  void PlanRebuilds();
  void RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work);
  void RecordBlas(ID3D12GraphicsCommandList* list, ListWork* work);
  void RecordCompaction(ID3D12GraphicsCommandList* list, ListWork* work);
  void RecordSample(ID3D12GraphicsCommandList* list, ListWork* work);
  void ProcessDraws(ID3D12GraphicsCommandList* list, ListWork* work);
  // A group of records in RecordDraws (a source list's, by its serial) and its share of the block: instances
  // [first, first + count) from the block's start.
  struct DrawGroup {
    uint64_t serial = 0;
    uint32_t first = 0, count = 0;
  };
  bool RecordDraws(ID3D12GraphicsCommandList* list, ListWork* work, const std::vector<DrawRecord>& records,
                   const std::vector<uint64_t>& serials, uint32_t* block, std::vector<DrawGroup>* groups,
                   DrawPath path);
  // Build 3 (5b): at a list's close, through its draws' descriptors (their heaps bound in it), what the batches read:
  // each draw's bone rows or its instances' LocalToWorld rows into a slot of the staging ring (DrawRecord::stage), and
  // the masks due into the mask pool. Prep runs under mutex_; Record runs unlocked on the caller's command list.
  // `bound`: the view heap already bound in `list` (a light draw, mid-list: no heap of the game's may be changed
  // there, and KeepOwnDraws leaves the list only draws of that heap); null at a close, which binds each draw's heap.
  void StageDrawsPrep(ListWork* work);
  void StagePropUvs(ListWork* work, const DrawRecord& d, uint32_t stamp);
  // Opaque LocalVF. The CPU only sees request keys and counts. A view holds onto its GPU
  // vertices until every source, reader and any deferred BLAS build has completed or been reset.
  static constexpr uint32_t kMeshViews = 8, kMeshTableBytes = FF7RT_MESH_CACHE * 16;
  static constexpr uint32_t kMeshFlags = kSlots * internal::kRequestRegion;
  static constexpr uint32_t kMeshTables = kMeshFlags + kSlots * 16;
  struct MeshKey {
    uint64_t key;
    uint32_t triangles, unused;
  };
  struct MeshAddress {
    uint64_t key = 0, address = 0;
  };
  static_assert(sizeof(MeshKey) == 16 && sizeof(MeshAddress) == 16);
  struct MeshEntry {
    Range result;
    uint64_t last = 0;
    bool building = false;
  };
  struct MeshView {
    uint64_t key = 0;
    Range arena{};
    uint32_t refs = 0, capacity = 0;
    bool submitted = false;
    std::vector<MeshKey> requests;
  };
  MeshView mesh_views_[kMeshViews];
  std::vector<MeshAddress> mesh_addresses_;
  std::vector<MeshEntry> mesh_entries_;
  uint32_t mesh_bytes_ = 0, mesh_sweep_ = 0, mesh_capacity_ = 16384;
  uint64_t mesh_last_ = kNoFrame;
  void ResetMeshlets();
  uint32_t MeshViewFor(uint64_t key);
  draws::MeshletView PinMeshView(uint32_t view, uint32_t slot);
  void SubmitMeshletList(uint32_t slot);
  void FinishMeshletList(Slot& s, bool executed);
  void ReadMeshletRequests(Slot& s, const Bulk& bulk);
  void RecordMeshletBuilds(ID3D12GraphicsCommandList* list, ListWork* work);
  uint32_t RecordMeshletInstances(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t key, uint32_t slot,
                                  uint32_t first);
  bool RecordMeshletProps(ID3D12GraphicsCommandList* list, ListWork* work);
  static void StageDrawsRecord(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12Resource* stage_res,
                               ID3D12Resource* masks_res, ID3D12Resource* places_res,
                               ID3D12DescriptorHeap* bound = nullptr);
  bool AllocateStage(uint32_t bytes, uint32_t* offset);  // in the staging ring; false when it went round too soon
  void DropSections();  // sections not drawn in the last kSectionUnseenFrames draw frames
  // The captures of the groups' materials (Group::Capture): masks at the masked prepass, albedo at the base pass.
  enum class CaptureKind : uint8_t { kMasks, kAlbedo };
  bool RecordCaptures(ID3D12GraphicsCommandList* list, ListWork* work, CaptureKind kind,
                      ID3D12DescriptorHeap* const* heaps, size_t heap_count);
  bool RoundDue(const Group::Capture& c) const;
  // The copies a cut needs: the culling and meshlet passes', and the LOD pass's unless the group's prefabs are known
  // to have no LOD hierarchy (session 31: such groups waited for it all session).
  static bool CopiesDone(const Group& g);
  void RecordRecords(ID3D12GraphicsCommandList* list, ListWork* work);  // the generations in use whose records are due
  // A round's list read back (`list` its bytes) or dropped (null): the slots of masked materials stay the group's.
  void EndRound(Group& g, CaptureKind kind, const uint8_t* list);
  void FreeCaptures(Group& g);  // the tables, the slots and the rounds in flight (after the quarantine)
  void RecordCheckList(ID3D12CommandQueue* queue, uint32_t region, const float* to_sun);
  uint32_t RecordEnvironment(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                             D3D12_GPU_VIRTUAL_ADDRESS globals, const float* origin, uint32_t region, uint32_t slot);
  uint32_t EnvironmentRoom(uint32_t points) const;
  void ReadEnvironment(const Slot& s, const Bulk& b);
  EnvironmentView EnvironmentOf(uint32_t serial);
  uint32_t RecordScene(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                       D3D12_GPU_VIRTUAL_ADDRESS globals, const float* origin, uint64_t view_key, uint8_t timing_kind,
                       std::string* why);
  // Build 3 (5b): a list's draws kept at its close for its view's batch (its serial in work->kept_serial), or
  // `at_light`, at its own light draw (work->light_serial).
  void KeepDraws(ListWork* work, bool at_light = false);
  // At a light draw that builds its view's scene (2026-12-08): the list's own draws of that view so far, whose
  // descriptors are in `bound_heap`, staged here and kept for the batch that follows, as a close would have (the game
  // records a pass of fewer than 64 draws in the list it is in, and with no parallel pass between them a frame's
  // characters, props and lighting are one list: all of a Queen's Blood match's, a few a frame in the open world).
  // The list's other draws stay for its close. Their serial is submitted with the list, before its scenes are filled
  // (SubmitKept in AtExecute).
  void KeepOwnDraws(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t view_key,
                    ID3D12DescriptorHeap* bound_heap);
  // A kept list (its serial, its view) is submitted to `queue`: its batch's blocks join scenes from now.
  void SubmitKept(uint64_t serial, uint64_t view_key, ID3D12CommandQueue* queue);
  // The kept draws of a list that will not run (its serial), dropped.
  void DropKept(uint64_t serial);
  // A view's kept draws in one batch in `list`: those of lists already submitted first, then, unless
  // `submitted_only`, those of lists not yet submitted; a block per source list, which joins a scene only once that
  // list is submitted. `kind` counts it (stats).
  void RecordKeptDraws(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t view_key, bool submitted_only,
                       uint64_t* kind);
  void RecordPresentBatches();  // at a present: the kept draws of views no scene took, in a list of ours
  // A list's readbacks before its close: its timings into its first record, its records, their range reads.
  void RecordReadbacks(ID3D12GraphicsCommandList* list, ListWork* work);
  // A command list of ours, recorded at a present and submitted to a queue the game's lists went to (the check's,
  // the kept draws' batch): kOwnAllocators allocators in turn, each reused once the GPU is done with its last list.
  static constexpr uint32_t kOwnAllocators = 3;
  struct OwnList {
    ID3D12CommandAllocator* allocators[kOwnAllocators] = {};
    ID3D12CommandQueue* queues[kOwnAllocators] = {};
    uint64_t values[kOwnAllocators] = {};
    uint32_t next = 0;
    ID3D12GraphicsCommandList4* list = nullptr;
  };
  bool CreateOwnList(OwnList* own, std::string* error);
  void ReleaseOwnList(OwnList* own);
  // The list open on its next allocator for `queue`; null when that allocator's last list is still on the GPU (or on
  // a failure).
  ID3D12GraphicsCommandList4* OpenOwnList(OwnList* own, ID3D12CommandQueue* queue);
  // Its readbacks recorded, closed and submitted to `queue`, its records followed as a game list's are; false (its
  // work undone) when it could not be closed.
  bool SubmitOwnList(OwnList* own, ID3D12CommandQueue* queue, ListWork* work);
  void ResetLocked(ListWork* work);  // AtReset's work, under mutex_
  bool AddBulk(uint32_t slot, Bulk::What what, uint64_t fingerprint, uint32_t serial, const Range& source);
  void UpdateWants();

  mutable std::mutex mutex_;
  ID3D12Device* device_ = nullptr;
  ID3D12Device5* device5_ = nullptr;
  ID3D12RootSignature* wind_root_ = nullptr;
  ID3D12PipelineState* wind_pso_ = nullptr;
  ID3D12PipelineState* wind_publish_ = nullptr;
  Range wind_cache_{};
  bool wind_cached_ = false;  // published clip confirmed by readback, independent of the mesh generation
  Settings settings_;
  ID3D12Resource* copies_ = nullptr;
  ID3D12Resource* work_ = nullptr;
  ID3D12Resource* soup_ = nullptr;
  ID3D12Resource* soup_uv_ = nullptr;
  ID3D12Resource* masks_ = nullptr;           // the mask pool: settings_.mask_slots slots of survey::kMaskSlotBytes
  ID3D12Resource* albedo_ = nullptr;          // the albedo tiles: settings_.albedo_tiles of survey::kAlbedoTileBytes
  ID3D12Resource* albedo_records_ = nullptr;  // per mesh record its albedo record: kRecords of 4 bytes
  ID3D12Resource* section_albedo_ = nullptr;  // the sections' albedo: section_slots_ of survey::kSectionBytes
  ID3D12Resource* records_ = nullptr;         // mesh records: kRecords of 8 bytes
  static constexpr uint32_t kRecords = 1u << 20;  // an instance's ID (24 bits) holds a record index
  static constexpr UINT kRecordsSoupMap = 12;     // mesh_records.hlsl's constants before the soup map, to a row's end
  ID3D12Resource* blas_ = nullptr;
  ID3D12Resource* scratch_ = nullptr;
  ID3D12Resource* survey_ = nullptr;
  ID3D12Resource* readback_ = nullptr;
  uint8_t* readback_bytes_ = nullptr;
  ID3D12Resource* bulk_ = nullptr;
  uint8_t* bulk_bytes_ = nullptr;
  ID3D12Resource* upload_ = nullptr;  // requests, kMaxRequests per slot
  uint8_t* upload_bytes_ = nullptr;
  ID3D12QueryHeap* timestamps_ = nullptr;  // pairs, a ring
  uint32_t next_query_ = 0;
  ID3D12DescriptorHeap* heap_ = nullptr;  // the depth's SRV for the check (a ring)
  uint32_t heap_next_ = 0;
  UINT heap_increment_ = 0;
  ID3D12RootSignature* environment_root_ = nullptr;  // a scene's environment (group_instances.hlsl)
  ID3D12PipelineState *environment_count_ = nullptr, *environment_decide_ = nullptr, *environment_place_ = nullptr,
                      *environment_rest_ = nullptr;
  ID3D12RootSignature* gather_root_ = nullptr;  // a scene's characters and props (scene_gather.hlsl)
  uint32_t last_scene_copies_ = 0;              // the copies the last scene read back left out (build 51)
  ID3D12PipelineState* gather_pso_ = nullptr;
  ID3D12RootSignature* check_root_ = nullptr;
  ID3D12PipelineState* check_clear_ = nullptr;
  ID3D12PipelineState* check_pso_ = nullptr;
  ID3D12PipelineState* check_sample_ = nullptr;
  // The check: its samples, View rows and origin (written at a base pass close, read at the present), our own list.
  static constexpr uint32_t kFrameViewBytes = 4352;  // View rows 0-159 at 0, the origin at 4096, then the samples
  // Characters' and props' instances: each list's in a block of a ring (kMaxDrawInstances at most a list), taken by
  // its view's scene once the list is submitted (docs/plan.md, "Stage 2 in game": frames by the View's contents).
  static constexpr uint32_t kMaxDrawsPerList = 4096, kMaxDrawInstances = 8192, kDrawRing = 8 * kMaxDrawInstances;
  // A block of the draw ring lives this many presents (our frames): the ring does not wrap twice within them, and a
  // scene takes no older block. By presents, not by the game's frame index, which each view counts on its own.
  static constexpr uint64_t kDrawBlockPresents = 8;
  static constexpr size_t kMaxDrawBlocks = 512;
  ID3D12Resource* draw_instances_ = nullptr;
  uint32_t draw_ring_next_ = 0;
  uint64_t draw_ring_lap_ = 0;       // the frame the ring last wrapped in
  std::vector<RingInfo> ring_info_;  // per instance of the draw ring (kDrawRing)
  // Notes of build 3 (7)'s guards and named checks in this log window, at most kGuardNotesPerWindow.
  uint32_t guard_notes_ = 0;
  static constexpr uint32_t kGuardNotesPerWindow = 6;
  // Notes of build 3 (7b)'s spikes of the sun's pass in this log window, at most kSpikeNotesPerWindow.
  uint32_t spike_notes_ = 0;
  static constexpr uint32_t kSpikeNotesPerWindow = 4;
  static constexpr double kCheckSuspectShare = 0.05;
  // The check's suspects in its record (depth_check.hlsl): their count at kSuspectsAt past its counters, then up to
  // kSuspects TLAS instance indices.
  static constexpr uint32_t kSuspectsAt = 384, kSuspects = 255;
  // Past them the first kPlaced suspects' placing, kPlacedBytes each (depth_check.hlsl says what).
  static constexpr uint32_t kPlacedAt = kSuspectsAt + 4 + 4 * kSuspects, kPlaced = 12, kPlacedBytes = 100;
  static_assert(64 + kPlacedAt + kPlaced * kPlacedBytes <= survey::kRecordBytes, "the check's record is read back");
  std::string DescribeRing(const RingInfo& r) const;

  static const char* PathName(uint8_t path);
  // Build 3 (7b): the sun's pass's times a present, a check started at a spike (SunPassTimed).
  PassTimes pass_times_;
  uint64_t last_spike_check_ = 0;  // our frame the last spike started a check in (0: never)
  static constexpr uint64_t kSpikeCheckFrames = 600;
  // Build 3 (7c): a first generation dropped as stale starts again no sooner than this many frames after it began.
  static constexpr uint64_t kStaleRetryFrames = 30;
  void SunPassTimed(double ms, uint64_t frame);
  static constexpr uint64_t kNoFrame = ~0ull;
  struct DrawBlock {
    uint32_t first = 0, count = 0;
    uint64_t view_key = 0;
    uint64_t submitted = 0;  // our frame its list was submitted in (kNoFrame: a batch's block whose list is not yet)
    uint64_t serial = 0;     // a batch's block: its source list's serial (0: a list processed in itself)
    uint64_t made = 0;       // our frame its instances were recorded in: blocks live kDrawBlockPresents from it
  };
  std::vector<DrawBlock> draw_blocks_;  // recorded lately, oldest first
  // Build 3 (5b): the draws of lists closed while no scene of their view was recorded, kept for its batch, by view;
  // and each such list by its serial: our frames it was kept and submitted in (kNoFrame: not yet), the queue.
  struct KeptDraws {
    uint64_t view_key = 0;
    uint32_t view_frame = 0xFFFFFFFFu;
    uint64_t kept = 0;  // our frame the first was kept
    std::vector<DrawRecord> draws;
    std::vector<uint64_t> serials;   // per draw: its list's
    FlatTable submitted_characters;  // (primitive, section) keys already staged in submitted lists of this view
  };
  std::vector<KeptDraws> kept_;
  static constexpr size_t kMaxKeptViews = 8;
  struct KeptList {
    uint64_t kept = 0, submitted = kNoFrame;
    uint32_t draws = 0;
    ID3D12CommandQueue* queue = nullptr;
  };
  std::unordered_map<uint64_t, KeptList> kept_lists_;
  uint64_t list_serial_ = 0;
  OwnList batch_own_;  // the present's batches
  // Build 3 (5b) after session 18: what the closes staged for the batches, in a ring: a slot is written once in
  // kStageLapPresents presents at most (a batch takes kept draws within kDrawBlockPresents, and the GPU runs it a few
  // frames later at most). A character's slot holds its section's bone rows as learned (kMaxBoneRows, 16 KB, until
  // then: the batch's counters bring them back a few frames later). Room for a load-in's first frames, when about 800
  // draws a frame are new (some 12 MB each), and for 16 presents of the deck's (about 2 MB each).
  static constexpr uint32_t kStageBytes = 96u << 20;
  static constexpr uint64_t kStageLapPresents = 2 * kDrawBlockPresents;
  ID3D12Resource* stage_ = nullptr;
  // The game's table of its props (scene_places.h): whether a new copy is wanted, and the present the last is of. One
  // so many presents old is of another place, as likely as not.
  static constexpr uint32_t kPlacesPresents = 240;
  ID3D12Resource* places_ = nullptr;
  std::atomic<bool> places_wanted_{false};
  uint64_t places_frame_ = kNoFrame;
  uint32_t stage_next_ = 0;
  uint64_t stage_lap_ = 0;    // the frame the ring last wrapped in
  uint32_t stage_stamp_ = 0;  // the last list's stamp (never 0: a slot never written holds 0)
  // Build 3 (5c): what the CPU writes for a batch (its instances' items, draws::InstanceItem), in an upload ring read
  // by the GPU in place, a piece written once in kStageLapPresents presents at most (as the staging ring). The deck's
  // batch takes about 35 KB.
  static constexpr uint32_t kBatchUploadBytes = 4u << 20;
  ID3D12Resource* batch_upload_ = nullptr;
  uint8_t* batch_upload_bytes_ = nullptr;
  uint32_t batch_upload_next_ = 0;
  uint64_t batch_upload_lap_ = 0;                              // the frame the ring last wrapped in
  bool AllocateBatchUpload(uint32_t bytes, uint32_t* offset);  // 256-byte aligned; false when it went round too soon
  std::unordered_map<uint64_t, uint32_t> bone_rows_;           // by mesh section: the rows its bones' view holds
  // The newest View frame index of a list submitted (a base pass, characters and props), once one was read.
  uint32_t newest_view_frame_ = 0;
  bool view_frame_known_ = false;
  uint32_t check_region_ = 0xFFFFFFFFu;  // the scene region the last check traced
  uint32_t last_check_instances_ = 0;    // its instances (for the log)
  std::unordered_map<uint64_t, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO> draw_prebuilds_;  // by triangles
  // Masked sections' masks in the pool: per section its slot, the frame it was last copied (copied again every
  // kDrawMaskRefresh frames: the game streams finer mips in by replacing the texture) and the draw frame it was last
  // drawn in. Once more than kKeptDrawMasks are held, those longest undrawn are given back (DropMasks), none drawn in
  // the last kMaskUnseenFrames draw frames: by then no section kept (kSectionUnseenFrames) can name its slot.
  // `clothes`: a character's, drawn by a base pass's shader of another model than hair (alpha.hlsli, kAlphaClothes; no
  // shadow pass's shader says). One with strands has kStrandsSlots slots and what its UVs for them are at
  // (DrawRecord::Strands), told by the first of its draws that names them and good for all of them.
  struct DrawMask {
    uint32_t slot = 0, slots = 1;
    uint64_t copied = 0, last = 0;
    uint32_t strands_at = draws::kNoStrands;
    bool clothes = false;
    // Of clothes: how many of the `of` triangles have no hole, by the copy `judged` of the mask (0: not known yet).
    uint64_t judged = 0;
    uint32_t whole = 0, of = 0;
  };
  // Above the soup slot (at most 4000 MiB / 36 bytes): alpha.hlsli's kAlphaClothes, kAlphaStrands and kAlphaHair.
  static constexpr uint32_t kClothesSection = 0x80000000u, kStrandsSection = 0x40000000u, kHairSection = 0x20000000u;
  // A cut-out section's record and how its UVs lie in the soup.
  struct CutOutSection {
    uint32_t mask_record = 0;  // its mask's record (its mask copied at a list's close: StageDraws); 0: opaque
    uint32_t flags = 0;        // a character's: kClothesSection, kStrandsSection, kHairSection
    uint32_t strands_at = draws::kNoStrands;
    // Clothes whose triangles are mostly without a hole (kSplitShare) are two geometries of a character's BLAS, those
    // triangles opaque and the others not (draw_geometry.hlsl, kSplit), clothes without any hole one, opaque: no ray
    // asks about them. (docs/recon.md, "Cut-out clothes are mostly whole".)
    bool split = false;
    uint32_t mask_slot = 0;
    uint64_t judge = 0;  // the copy of its mask that its next geometry pass judges its triangles by; 0: no need
    uint32_t Geometries() const { return split ? 2 : 1; }
    // The slots of the soup that `triangles` of it take.
    uint32_t SoupSlots(uint32_t triangles) const {
      return split || (flags & kStrandsSection) != 0 ? 2 * triangles : triangles;
    }
  };
  static constexpr uint32_t kSplitShare = 4;  // a quarter of its triangles at least
  std::unordered_map<uint64_t, DrawMask> draw_masks_;
  static constexpr uint64_t kDrawMaskRefresh = 600;
  static constexpr uint32_t kMaxDrawMasks = 512, kDrawMaskCopiesPerList = 8, kKeptDrawMasks = 256;
  void DropMasks();
  // The mesh sections of people and creatures, each with the draw frame it was last drawn in: those a base pass draws
  // as skin, hair, fur or eyes (DrawRecord::body), and what is drawn with one of them as one mesh, as their clothes
  // are. No shadow pass's draw says it. They alone stop the light that shines on the cast from beyond the set
  // (draws::kBodies). The hull of the aircraft in Chapter 12 is a skinned mesh as well. Taken for a body, it kept most
  // of that light from the people inside it: their faces had a sixth of the game's light (2026-12-25).
  std::unordered_map<uint64_t, uint64_t> bodies_;
  static constexpr uint64_t kBodyUnseenFrames = 18000;
  // The mesh sections that a base pass draws from their front alone (DrawRecord::one_sided), as bodies_: a set's or a
  // prop's. Seen from behind the game does not show them, and no light of ours meets them there either
  // (scene_rays.hlsli, kAsDrawn): the portholes of Chapter 12's aircraft are holes in the cabin's lining alone, with
  // the hull's skin whole behind them, and out of the cabin the game shows the land through it (2026-12-28).
  std::unordered_map<uint64_t, uint64_t> one_sided_;
  bool OneSided(uint64_t section) {
    const auto it = one_sided_.find(section);
    if (it == one_sided_.end()) return false;
    it->second = draw_frames_;
    return true;
  }
  // Whether a section is one of them, drawn in this frame.
  bool TakeBody(uint64_t section) {
    const auto it = bodies_.find(section);
    if (it == bodies_.end()) return false;
    it->second = draw_frames_;
    return true;
  }
  // A cut-out prop's UVs, copied out of the game's vertex fetch buffer at the close of a list that drew it, for the
  // batch that builds its section next: by section, where in the staging ring and under which stamp. A batch takes
  // them for kDrawBlockPresents, as it takes the draws (the ring keeps a slot longer); a section still without its UVs
  // has them copied again after half of that. At most kUvBytesPerPresent a present, and one section's always.
  struct StagedUvs {
    uint32_t offset = 0, stamp = 0, triangles = 0;
    uint64_t frame = 0;
  };
  std::unordered_map<uint64_t, StagedUvs> staged_uvs_;
  static constexpr uint32_t kUvBytesPerPresent = 8u << 20;
  uint32_t uv_bytes_this_frame_ = 0;
  const StagedUvs* StagedUvsOf(uint64_t section, uint32_t triangles, uint64_t presents) const {
    const auto it = staged_uvs_.find(section);
    return it != staged_uvs_.end() && it->second.triangles == triangles && frame_ - it->second.frame <= presents
               ? &it->second
               : nullptr;
  }
  // A character's or prop's section kept across frames (stage 2): its triangles in our soup and its BLAS. A prop's are
  // built once, and again after kPropRefreshFrames frames it is taken in (the game's buffer range may come to hold
  // another mesh); a character is skinned again and its BLAS refit every frame it is taken in, built again after
  // character_rebuild_frames of them. Counted in its own frames, not in presents: a check with ours off would find
  // every section due (session 15). Keyed by
  // the draw's section (its index range), for a character also by how many times that range was drawn before it in
  // the frame (two characters of one mesh, each in its own pose).
  struct Section {
    bool skinned = false;
    bool opaque = true;  // its BLAS was built opaque (no mask then)
    uint32_t triangles = 0;
    Range soup, blas;               // soup in triangles (one with strands has two slots each: SoupSlots)
    Range record;                   // its mesh record (a 256-byte piece of records_)
    uint32_t albedo = 0xFFFFFFFFu;  // stage 4: its slot in section_albedo_ (none yet: ~0)
    uint64_t built = 0;             // the frame it was last built (0: never)
    uint32_t uses = 0;              // the draws it was taken for since it was last built
    uint32_t rebuild_after = 0;     // ... after how many it is due to be built again
    uint32_t uv_triangles = 0;      // a cut-out prop's: of how many triangles its soup holds the fetched UVs
    uint64_t last = 0;              // the draw frame (draw_frames_) it was last drawn in
    // Session 109, for a check's note: the draw frames a base pass's and a shadow pass's draw of it were last taken
    // in (0: none yet), and what its last draw said of it (DrawRecord's casts, masked, may_mask, material).
    uint64_t last_base = 0, last_shadow = 0, material = 0;
    bool game_casts = false, game_masked = false, may_mask = false;
    // Whether it ages in frames: the game casts with it, or it was last taken as a kind of non-caster wanted every
    // frame (EveryFrame). One taken for checks alone ages in checks: the check (check_serial_) it was last drawn in.
    bool caster = true;
    uint64_t last_check = 0;
    // The list that last built its BLAS (a draw slot and its use): until it is submitted no other list uses that BLAS
    // (the list may run after them on the GPU). They keep to the BLAS before it, `prior` (its opacity and triangle
    // count with it), refit in place or placed as it is, when it is of their draw's shape; a section built again goes
    // into a range of its own for that. The prior is freed once the building list has run.
    uint32_t build_slot = 0xFFFFFFFFu;
    uint64_t build_use = 0;
    Range prior;
    bool prior_opaque = true;
    uint32_t prior_triangles = 0;
    // The prebuild sizes of its BLAS's shape (its key in draw_prebuilds_), kept so that a refit asks no map.
    uint64_t prebuild_key = ~0ull;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild = {};
  };
  std::unordered_map<uint64_t, Section> sections_;
  // Build 3 (5d): a character's BLAS: the sections a batch takes from one list with one Primitive buffer, as casters
  // (each a section in sections_ for its triangles, by the character's key and its mesh section), a geometry a section
  // in the order of their mesh sections, built with updates allowed and refit once a frame; one instance. Its key: its
  // mesh sections and its occurrence among the frame's characters with the same ones (the game gives a character's
  // Primitive buffer another address every frame, session 24). Its signature (the sections' keys, triangle counts and
  // opacities) changes when a section comes, goes or changes: it is built again.
  struct Character {
    Range blas, prior;  // as a section's: the prior while a list not yet submitted builds `blas`
    uint64_t signature = 0, prior_signature = 0;
    uint32_t triangles = 0, sections = 0;
    uint64_t built = 0;  // our frame of its last build (0: never or undone)
    uint32_t uses = 0, rebuild_after = 0;
    uint32_t build_slot = kNoWord;
    uint64_t build_use = 0;
    uint64_t last = 0;  // draw_frames_ it was last taken in
    bool body = false;  // a person or a creature (bodies_)
    Range records;      // 8 bytes a geometry when any of its sections is masked (alpha.hlsli)
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild = {};  // for prebuild_signature
    uint64_t prebuild_signature = 0;
  };
  std::unordered_map<uint64_t, Character> characters_;
  void UndoCharacterBuild(Character& c, bool fresh);
  // Presents whose frame's draws were wanted: sections age in these, so they are kept while ours is off (draws are
  // then processed in a check's frame alone) and are all there when it is switched back on. Sections the game does not
  // cast with age in checks instead (check_serial_: a check's period of wanted non-casters, counted at its start):
  // dropped once kNonCasterUnseenChecks checks went by without them. Counted from 1 (0: never).
  uint64_t draw_frames_ = 1;
  uint64_t check_serial_ = 0;
  static constexpr uint64_t kNonCasterUnseenChecks = 2;
  // A build of a list that does not happen after all: the section's new range freed (`fresh`: it was never used), and
  // the BLAS before it stands again; without one it is built when next drawn.
  void UndoBuild(Section& s, bool fresh);
  // Room for a character's or prop's BLAS of that many bytes; without any a kept group of the environment is dropped.
  bool RoomForBlas(uint64_t bytes, Range* room);
  bool RoomForSection(uint32_t slots, Range* room);  // the same in the soup
  // Per frame and view (the draws' ViewKey): how many times each section range was drawn so far, a character's
  // occurrence, and the characters taken (Primitive buffer and section: the shadow passes and the base pass draw each
  // with the same Primitive buffer, docs/recon.md "The sun's shadow passes' draws"). The last kOccurrenceViews (lists
  // of two frames may close interleaved); a new view takes the oldest's tables, emptied (build 3 (5c): no allocation).
  struct Occurrences {
    uint64_t view_key = 0;  // the draws' ViewKey; when it was not read, our frame with the top bit set
    FlatTable counts;
    FlatTable taken;  // keys only
  };
  static constexpr size_t kOccurrenceViews = 4;
  std::vector<Occurrences> occurrence_views_;
  // Build 3 (5f): the batches' working vectors, kept between calls (under mutex_, one batch at a time), so that a
  // steady frame allocates nothing for them (session 21: allocations were about 1% of the RHI thread's samples).
  enum class DrawWork : uint8_t { kKeep, kBuild, kRefit };
  struct DrawItem {  // RecordDraws: a record taken (or a character's first), with its section and what its BLAS gets
    const DrawRecord* d = nullptr;
    Section* s = nullptr;
    Character* c = nullptr;                       // build 3 (5d): a character's item (its sections are draw_members_)
    uint64_t key = 0;                             // its section's, or its character's
    uint64_t serial = 0;                          // its record's list
    uint32_t member_first = 0, member_count = 0;  // a character's members
    uint32_t geometry_first = 0, geometry_count = 0;  // and its BLAS's geometries
    bool skip = false;                                // omitted before assigning instance slots
    DrawWork work = DrawWork::kKeep;
    uint32_t triangles = 0, instance_first = 0;
    CutOutSection cut;
    StagedUvs uvs;           // a cut-out prop's build: its UVs' slot (stamp 0: none, those in the soup stay)
    bool prior = false;      // refits or places the section's prior BLAS (its last build's list is not submitted)
    bool opaque = true;      // its BLAS's opacity: its instance's ID names a mesh record when it is not
    bool fresh = false;      // its BLAS range was allocated in this list (never used by the GPU yet)
    bool body = false;       // a person's or a creature's (bodies_)
    bool one_sided = false;  // all of it (one_sided_), and no body
    uint64_t taken = 0;      // a character: its identity in the frame's taken set
    Range scratch;
    bool scratch_turn = false;                 // its scratch is an earlier build's of the batch: a barrier before it
    D3D12_RAYTRACING_GEOMETRY_DESC desc = {};  // its one geometry (`inputs` points at it once the items stay put)
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
  };
  std::vector<DrawItem> draw_items_;
  struct CharacterPlan {
    uint32_t item;
    uint64_t signature;
    bool changed;
  };
  std::vector<CharacterPlan> character_plans_;
  struct DrawMember {  // RecordDraws (build 3 (5d)): a character's section: its geometry pass and its BLAS geometry
    const DrawRecord* d = nullptr;
    Section* s = nullptr;
    uint64_t key = 0, taken = 0;
    uint32_t item = 0, triangles = 0;
    CutOutSection cut;
    bool opaque = true;
  };
  std::vector<DrawMember> draw_members_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> draw_geometries_;  // the characters' BLASes' geometries
  FlatTable draw_people_;           // the Primitive buffers with a person or creature (bodies_), within the batch
  FlatTable draw_character_items_;  // a batch's characters: Primitive buffer -> its item + 1 (within the batch only)
  // A batch's cut-out props by the section their mesh has when drawn solid (DrawRecord::over): the first item of that
  // section + 1, and per item the next one of its section + 1 (empty in a batch with no cut-out prop).
  FlatTable draw_solids_;
  std::vector<uint32_t> draw_next_solid_;
  FlatTable stage_seen_;                   // StageDrawsPrep: characters already staged in the current list
  std::vector<size_t> batch_order_;        // RecordKeptDraws: the kept draws, the submitted lists' first
  std::vector<DrawRecord> batch_records_;  // and those taken, in that order
  std::vector<uint64_t> batch_serials_;
  std::vector<DrawGroup> batch_groups_;
  std::vector<DrawRecord> light_rest_;  // KeepOwnDraws: the list's draws left for its close
  std::vector<KeptDraws> kept_spare_;   // the vectors of views taken or dropped, emptied, for the next one kept
  void RecycleKept(KeptDraws& k);
  std::vector<const Group*> scene_items_;  // RecordEnvironment: the groups a scene may hold
  static constexpr uint64_t kPropRefreshFrames = 600, kSectionUnseenFrames = 120, kMaskUnseenFrames = 240;
  // DropSections walks every section and character: once in kSectionSweepPresents presents (session 25: every present
  // it was 0.5% of the RHI thread's samples), a section then dropped that many presents late at most.
  static constexpr uint32_t kSectionSweepPresents = 32;
  uint32_t presents_since_sweep_ = 0;
  // The scenes (stage 2), built at the sun's draws, one per view of a frame: the environment's instances and then
  // kSceneDrawSlots of characters and props in a region of scene_instances_, the TLAS over all of them in scene_tlas_
  // of the same region; the table of groups and prefabs the CPU writes for the environment's passes
  // (group_instances.h) in a region of scene_tables_, taken from
  // free_table_regions_ and given back once the GPU is done with the list the scene was built in (its scene slot read
  // back). The characters and props are those of the lists submitted with the scene's view before the scene's own
  // list is (build 3 (2): Unreal may record the lighting before it submits a frame's character lists, session 15):
  // gathered (scene_gather.hlsl) from the draw ring by a table at kBlockTableAt in the scene's table region that
  // FillScene writes at that submission; the slots it does not fill hold inactive instances.
  static constexpr uint32_t kSceneRegions = 2, kSceneTableRegions = 6;
  struct PalmRegion {
    Range soup, records, blas, scratch, placements;
    uint32_t stride = 0;
    uint32_t completed_generation = 0;
    uint64_t completed_order = 0, builds = 0, refits = 0;
  };
  PalmRegion palm_[kSceneRegions]{};
  ID3D12RootSignature* pose_root_ = nullptr;
  ID3D12PipelineState* pose_pso_ = nullptr;
  uint64_t pose_report_ = 0;
  static_assert(kSceneDrawSlots <= kMaxDrawInstances, "a scene region holds the environment and kMaxDrawInstances");
  static constexpr uint32_t kBlockTableBytes = static_cast<uint32_t>(16 + 16 * kMaxDrawBlocks);  // header, entries
  static constexpr uint32_t kBlockTableAt = (1u << 20) - ((kBlockTableBytes + 255) & ~255u);     // in kTableHalf
  // Before the block table, the slots the scene's Reset clears (RecordSectionAlbedo): kSceneResets, a uint each. The
  // environment's groups and prefabs end before it.
  static constexpr uint32_t kSceneResets = 1024, kResetTableAt = kBlockTableAt - 4 * kSceneResets;
  // Before those, the environment's origin as the scene's instance pass reads it (group_instances.hlsl's Globals): our
  // copy of the base pass's MassiveEnvironmentOrigin, a constant buffer of the scene's own.
  static constexpr uint32_t kOriginTableAt = kResetTableAt - 256;
  static constexpr uint32_t kScenePrefabs = (kOriginTableAt - FF7RT_PREFABS_AT) / FF7RT_PREFAB_BYTES;
  // What the environment's passes give back (group_instances.h), per table region, behind work_'s status words; and
  // the blocks they work in, per scene region.
  static constexpr uint32_t kEnvironmentBytes =
      (FF7RT_ENVIRONMENT_HEADER + FF7RT_GROUPS * FF7RT_ENVIRONMENT_GROUP + 255) & ~255u;
  static constexpr uint32_t kWorkStart = kStatusBytes + kSceneTableRegions * kEnvironmentBytes;
  static constexpr uint32_t kSceneBlockBytes = (FF7RT_BLOCKS + 1) * FF7RT_BLOCK_BYTES;
  ID3D12Resource* scene_blocks_ = nullptr;
  // What the last scenes read back held: at which step, how many points were placed, how many the game would draw, of
  // how many. The next scene's environment gets room for what the game would draw, and some more, as the scenes of
  // its own shot told (EnvironmentRoom): a TLAS costs by its room. A shot's first frames have room for all.
  struct EnvironmentRead {
    uint32_t shot = 0, points = 0, step = 0, placed = 0, wanted = 0, groups = 0, serial = 0, room = 0;
  };
  static constexpr uint32_t kEnvironmentReads = 8;
  EnvironmentRead environment_reads_[kEnvironmentReads] = {};
  uint32_t environment_read_ = 0, environment_step_ = 0;  // the newest; the highest step in this log window
  uint32_t shot_ = 1, shot_frame_ = 0xFFFFFFFFu;          // counted at the cuts (NoteShot), the View frame of the last
  float least_size_scale_ = 1;                            // SetLeastSize
  // A scene's table filled now (its list being submitted, or ours about to be): the blocks of its view submitted so
  // far, its draws and total set.
  void FillScene(uint32_t region);
  ID3D12Resource* scene_instances_ = nullptr;
  ID3D12Resource* scene_tables_ = nullptr;
  uint8_t* scene_tables_bytes_ = nullptr;
  ID3D12Resource* scene_tlas_[kSceneRegions] = {};
  ID3D12Resource* scene_tlas_scratch_ = nullptr;
  uint32_t scene_capacity_ = 0;  // instances per scene region
  // The scene each region holds (a region is built again two scenes later), keyed by its view; the scene slot of the
  // list it was built in tells whether that list is submitted (its TLAS can be traced by a list of ours) and when the
  // GPU is done with its table region (given back then).
  struct Scene {
    uint64_t view_key = 0;
    uint32_t environment = 0, draws = 0, total = 0, groups = 0;  // draws, total: once filled
    uint32_t record = 0xFFFFFFFFu;
    uint64_t record_use = 0;
    uint64_t built = 0;                   // our frame it was built in
    uint32_t serial = 0;                  // build 61: its layout in layouts_
    uint32_t table_region = 0xFFFFFFFFu;  // its region of scene_tables_ (the block table at kBlockTableAt)
    bool filled = false;                  // its characters and props chosen (FillScene)
    // Build 3 (7), to name its instances: the blocks of the draw ring gathered (their first ring index, count and
    // first character and prop slot).
    struct Gathered {
      uint32_t first = 0, count = 0, at = 0;
    };
    std::vector<Gathered> gathered;
  };
  uint32_t late_notes_ = 0;  // late lists noted in this log window
  static constexpr uint32_t kLateNotesPerWindow = 4;
  Scene scenes_[kSceneRegions];
  uint32_t scene_next_ = 0;  // the region of the next scene
  std::vector<uint32_t> free_table_regions_;
  // The environment's place, from the last base pass list submitted: its MassiveEnvironmentOrigin read on the CPU
  // (env_origin_read_; else its $Globals' address, as the offline tests give it), and our frame then. A scene holds the
  // environment only while the game draws it: within kEnvironmentPresents of that list (the characters' and props'
  // blocks live as long). In a Queen's Blood match the game draws no environment for minutes while its lighting goes
  // on; the address then pointed into memory the game had reused, and the scenery landed anywhere, in some frames in
  // front of the camera (2026-12-08: the whole frame flickered between our lighting and the game's).
  static constexpr uint64_t kEnvironmentPresents = kDrawBlockPresents;
  D3D12_GPU_VIRTUAL_ADDRESS env_globals_ = 0;
  float env_origin_[3] = {};
  bool env_origin_read_ = false;
  uint64_t env_base_frame_ = kNoFrame;
  bool env_drawn_ = true;  // whether the last scene at a light's draw held it (a note when that changes)
  uint64_t slot_uses_ = 0;
  // Whether a scene slot's list has been submitted: its use has moved past kRecorded (or the slot was reused).
  bool Submitted(uint32_t slot, uint64_t use) const {
    return slot < slots_.size() && (slots_[slot].use != use || slots_[slot].state != SlotState::kRecorded);
  }
  // Whether a scene's list has run, or is submitted to `queue` (so that a list submitted to it now runs after it). A
  // scene whose list never runs is cleared (ResetLocked): a slot used again means that its list ran.
  bool SceneReady(const Scene& scene, ID3D12CommandQueue* queue) const {
    if (scene.record >= slots_.size()) return false;
    const Slot& s = slots_[scene.record];
    if (s.use != scene.record_use || s.state == SlotState::kFree) return true;
    return s.state != SlotState::kRecorded && s.queue == queue;
  }
  // The check's sample (at a base pass close), traced at a present once its list is submitted (AtPresent); dropped
  // when that does not happen within kCheckWaitFrames. With no sun's scene of its view within kCheckOwnScenePresents
  // of its submission, it builds its own (its blocks live kDrawBlockPresents).
  struct PendingCheck {
    bool sampled = false;
    uint64_t view_key = 0, sampled_frame = 0;  // the sample's view (its ViewKey), and our frame then
    uint32_t view_frame = 0xFFFFFFFFu;         // its View_StateFrameIndex
    uint32_t samples_x = 0, samples_y = 0, step = 1;
    ID3D12CommandQueue* queue = nullptr;  // the queue its list was submitted to (null: not yet)
    uint64_t submitted_frame = 0;         // our frame then
  };
  static constexpr uint64_t kCheckWaitFrames = 240, kCheckOwnScenePresents = 4;
  static_assert(kCheckOwnScenePresents < kDrawBlockPresents, "the blocks of a check's view live until it builds");
  ID3D12Resource* check_frame_ = nullptr;
  uint32_t check_frame_bytes_ = 0;
  PendingCheck pending_check_;
  OwnList check_own_;  // the check's list
  uint32_t copies_bytes_ = 0, work_bytes_ = 0, soup_triangles_ = 0;
  uint32_t mask_slots_ = 0;     // Settings::mask_slots, the pool's slots
  uint32_t albedo_tiles_ = 0;   // Settings::albedo_tiles
  uint32_t section_slots_ = 0;  // Settings::albedo_sections
  uint64_t blas_bytes_ = 0, scratch_bytes_ = 0;
  Allocator copies_alloc_, work_alloc_, soup_alloc_, blas_alloc_, scratch_alloc_, bulk_alloc_;
  Allocator mask_alloc_;  // pool slots, 256 "bytes" each: rounds take up to kMaskClaims in one piece and give back each
  Allocator albedo_alloc_;   // the same for the albedo tiles
  Allocator section_alloc_;  // the sections' albedo slots, 256 "bytes" each
  // Stage 4: slots taken by a new section since the last scene (cleared by the next scene's Reset, kSceneResets at
  // most a scene); the samplings so far (their cells: survey::SectionSampleCell); the Reset and Finalize pipelines.
  std::vector<uint32_t> section_resets_;
  uint32_t section_samplings_ = 0;
  ID3D12RootSignature* section_root_ = nullptr;
  ID3D12PipelineState* section_reset_pso_ = nullptr;
  ID3D12PipelineState* section_finalize_pso_ = nullptr;
  // A section's albedo record (survey::kAlbedoSection | its slot), its slot taken now if it has none; 0 without room.
  uint32_t SectionAlbedoRecord(Section& s);
  // At a scene's build (RecordScene): new slots cleared, then every slot's sums since the last one taken into its
  // average (section_albedo.hlsl), with `table_region` the scene's (its reset list).
  void RecordSectionAlbedo(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t table_region);
  Allocator records_alloc_;
  ID3D12RootSignature* records_root_ = nullptr;
  ID3D12PipelineState* records_pso_ = nullptr;
  static constexpr uint32_t kLodHierarchyFlag = 2;  // PrimitiveInfo +12: the prefab's meshes have the hierarchy
  // A size or decode goes to the shadow mesh passes once it has waited this long for a base pass (and, without texture
  // coordinates there, stuck_frames). Only a recent find in that pass needs work between surveys.
  static constexpr uint64_t kShadowAfterFrames = 30;
  static constexpr uint64_t kSurveyReadFrames = 4;  // a survey's readback, recorded to processed, at the most
  static constexpr uint32_t kMostParked = 2;     // rebuilds kept waiting out of view, for each at work (PlanRebuilds)
  static constexpr uint64_t kGlanceFrames = 30;  // and with memory short none that was out of view for longer
  static constexpr uint32_t kCaptureRoundsPerClose = 4;  // per kind
  static constexpr uint64_t kCaptureSeenFrames = 300;  // a group gets rounds while a survey of its pass found it lately
  static constexpr uint64_t kCaptureRoundFrames = 10;  // after a round that claimed something
  static constexpr uint64_t kCaptureRetryFrames = 1;   // after one that claimed nothing: in the next list
  static constexpr uint32_t kCaptureEmptyRounds = 16;  // in a row (twice round the game's eight lists), then idle
  static constexpr uint64_t kCaptureIdleFrames = 120;
  // Per capture kind (masks, albedo): the lists with dispatches of its pass closed in this frame so far, and in the
  // last frame that had any (at least 1).
  struct CaptureCloses {
    uint64_t frame = ~0ull;
    uint32_t count = 0, lists = 1;
  };
  CaptureCloses capture_closes_[2];
  StatusWords copy_words_, work_words_;
  uint32_t next_ticket_ = 1, next_serial_ = 1;
  uint64_t next_submit_order_ = 0;
  std::vector<uint32_t> ready_slots_;  // at a present: the slots whose fences passed, in submission order
  std::vector<Slot> slots_;
  uint32_t next_slot_ = 0;
  std::unordered_map<ID3D12CommandQueue*, Queue> queues_;
  std::unordered_map<uint64_t, Group> groups_;
  std::unordered_map<uint32_t, uint64_t> globals_;  // global slot -> the group last seen there
  // Build 50: the groups kept out of their slots at the last present's sweep, and whether a group's work waited for
  // room since (NoRoom: a kept group then goes).
  uint32_t kept_groups_ = 0;
  bool short_of_room_ = false;
  const char* refused_ = "";  // the last that found no room (NoRoom): of which buffer, how much
  uint64_t refused_bytes_ = 0;
  // Build 61 (NoteFit): the last scenes' layouts by serial (a judgement is read 8 records after it traced its scene,
  // and kSceneRegions are rebuilt every frame); the last judgement read that did not fit; the watch (the base pass
  // surveyed every frame) from and until; the last judgement read; the last frames whose base pass surveys were read
  // (a ring, as recorded).
  static constexpr uint32_t kLayouts = 32;
  static constexpr uint64_t kDrawnWindow = 64, kDrawnMargin = 16, kWatchFrames = 64, kAbsentFrames = 24;
  static constexpr uint64_t kDropQuiet = 30;  // a drop: the first judgement not to fit after so many frames
  struct Layout {
    uint32_t draws = 0;
    uint64_t waiting = 0, no_room = 0;
    uint32_t serial = 0, environment = 0;  // serial 0: none
    // Each group's first instance (rising), its fingerprint: once the scene is read back (ReadEnvironment). A group
    // with nothing in the scene begins where the next one does.
    std::vector<std::pair<uint32_t, uint64_t>> groups_at;
    uint64_t GroupAt(uint32_t instance, uint32_t* first) const;  // 0: none
  };
  Layout layouts_[kLayouts];
  uint32_t scene_serial_ = 0;
  uint64_t last_unfit_ = 0, watch_from_ = 0, watch_until_ = 0, last_fit_record_ = ~0ull;
  uint32_t last_verdict_ = 0;  // build 63: the newest judgement's read (NoteFit), 0 fits
  uint64_t last_cut_ = 0;      // build 63: frame_ at the last NoteCut
  static constexpr uint32_t kSurveyedFrames = 64;
  uint64_t surveyed_[kSurveyedFrames] = {};
  uint32_t surveyed_next_ = 0;
  uint64_t frame_ = 1;  // presents, counted from 1: whatever is kept by its frame has 0 for never
  // RecordCompaction: a BLAS slot's record holds what each of its builds takes compacted (8 bytes, from kSizesAt); a
  // frame's copies and the bytes they read; and the room no build takes, for the copies to go into.
  static constexpr uint32_t kSizesAt = 64, kMostSizes = (survey::kRecordBytes - kSizesAt) / 8;
  static constexpr uint32_t kCompactCopies = 128, kCompactBytes = 32u << 20;
  uint64_t CompactReserve() const { return settings_.compact ? std::min<uint64_t>(blas_bytes_ / 32, 32u << 20) : 0; }
  uint64_t compacted_frame_ = kNoFrame;
  uint32_t builds_this_frame_ = 0, most_builds_ = 0;  // most_builds_: in a frame of this log window
  uint64_t triangles_this_frame_ = 0;
  uint64_t light_batch_frame_ = kNoFrame, environment_first_ = kNoFrame, environment_built_ = kNoFrame;
  DecodeBatches decode_batches_;
  survey::ResidencyWatch watches_[internal::kMaxWatches] = {};
  uint32_t watch_count_ = 0;
  std::atomic<bool> wants_[kPassKinds] = {};
  std::atomic<bool> check_wanted_{false};
  std::atomic<bool> draws_wanted_{false};
  std::atomic<bool> noncasters_wanted_{false};
  std::atomic<bool> noncaster_props_wanted_{false};
  std::atomic<bool> noncaster_skinned_wanted_{false};
  std::atomic<bool> noncaster_skinned_cast_{false};
  // The first View frame index a check may sample since it was asked for: two past the newest submitted then, so
  // that every list of that frame closed with the non-casters wanted. kNoWord: none asked, or frames not known.
  uint32_t check_first_frame_ = 0xFFFFFFFFu;
  std::atomic<bool> scene_on_{true};
  bool surveys_paused_ = false;
  bool base_surveys_ = true;     // the next closes survey their base pass dispatches (else only their depth is kept)
  bool masked_surveys_ = true;   // the next closes survey their masked prepass dispatches (rounds due, or every)
  bool albedo_surveys_ = true;   // ... and their base pass dispatches' materials
  bool check_recorded_ = false;  // one check in flight at a time (sampled, or recorded at the present)
  Stats stats_, reported_;
  uint64_t reported_frame_ = 0;
  // The window's wall clock at its last report: the frame's own time a present (the whole frame, the game's work and
  // ours, as PresentMon's frame time; CLAUDE.md, "judge a cost by the whole frame").
  std::chrono::steady_clock::time_point reported_time_{};
  std::vector<std::string> notes_;
  // With crash reports on, keep the completed large and full-batch decodes apart from ordinary group notes.
  std::vector<std::string> decode_notes_;
  uint32_t decode_notes_dropped_ = 0;
  uint32_t notes_dropped_ = 0;
  std::vector<CheckResult> checks_;
};

}  // namespace ff7rt::capture
