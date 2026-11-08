// The environment capture inside the game (docs/plan.md, "Stage 1 in game: the capture"), with no ReShade in it so
// an offline test can drive it over simulated frames. Per rendering group, keyed by the fingerprint of its control
// points, it runs:
//   surveys  at the game's culling-chain dispatches (recorded just before the game's own; the caller puts the game's
//            compute state back) and base pass dispatches (at the command list's close), every `survey_every` frames
//            and whenever requests of that kind are pending;
//   copies   of the culling, LOD and meshlet passes' arrays into our copies buffer, repeated until a survey reports
//            them done; the resident mips again whenever their hash changes (and everything below again);
//   the cut  on the copies, at a list's close;
//   size and decode through the base pass's own tables at its list's close: the meshes' triangle counts (read back),
//            then their triangles into the soup;
//   BLASes   one per prefab (a range of meshes, PrimitiveInfos read back), one geometry per mesh, at a list's close;
//   the check once per `RequestCheck`: every captured group's control points become TLAS instances, the TLAS is
//            built and rays from the camera through the game's depth samples are traced against it.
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

#include "survey.hpp"

namespace ff7rt::capture {

struct Settings {
  uint32_t copies_mb = 256, work_mb = 256, soup_mb = 512, blas_mb = 1024, scratch_mb = 256;
  uint32_t survey_every = 60;  // frames between surveys of every dispatch
  uint32_t max_instances = 1u << 18;
  uint32_t check_step = 4;    // the check traces every check_step-th pixel in x and y
  bool check_image = false;   // read the check's distances back for an image
};

// The base pass's scene depth and constant buffers, for the check.
struct DepthInfo {
  ID3D12Resource* depth = nullptr;  // the depth plane is read through an SRV of `srv_format`
  DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, globals = 0;  // View (b1) and $Globals (b0) of that dispatch
};

// What one command list did with us. Lives with the command list (ReShade private data, or the test).
struct ListWork {
  struct Base {
    survey::GameBindings game;
    ID3D12DescriptorHeap* heap = nullptr;
  };
  enum class State : uint8_t { kCommon, kUav, kRead, kCopySource };
  std::vector<uint32_t> records;  // record slots written in this list
  std::vector<Base> bases;        // base pass dispatches, surveyed at the close
  DepthInfo depth;                // the last base pass dispatch's, for the check
  bool depth_touched = false;     // a barrier on the depth came after it: no check in this list
  State survey = State::kCommon, copies = State::kCommon, work = State::kCommon, soup = State::kCommon,
        instances = State::kCommon;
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
  uint32_t groups = 0, instances = 0;
};

class Manager {
 public:
  bool Initialize(ID3D12Device* device, const Settings& settings, std::string* error);
  void Shutdown();

  // Cheap: whether this kind of dispatch should be surveyed now.
  bool Wants(PassKind kind) const { return wants_[static_cast<int>(kind)].load(std::memory_order_relaxed); }

  // A culling-chain dispatch is about to run with the game's state set (its descriptor heap bound): records our
  // survey and the pending copies. True when it recorded something; the caller then puts the game's compute root
  // signature, root arguments and pipeline back.
  bool AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game);

  // A base pass dispatch, surveyed (and decoded) at the list's close through `heap`; `depth` for the check.
  void AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                      const DepthInfo& depth);

  // Just before the list is closed (nothing of the game's follows): the base pass surveys and decodes, the cuts and
  // BLAS builds due, the check if one is wanted, and the copies to the readback buffers. Binds descriptor heaps and
  // leaves our state bound.
  void AtClose(ID3D12GraphicsCommandList* list, ListWork* work);

  // The list is about to be submitted to `queue`; or it was reset without being submitted.
  void AtExecute(ID3D12CommandQueue* queue, ListWork* work);
  void AtReset(ListWork* work);

  // At present: fences for this frame's submissions, the readbacks that are done, the next frame's wishes.
  void AtPresent();

  // The check runs at the next base pass close with depth information and captured groups.
  void RequestCheck() { check_wanted_ = true; }

  // Log lines since the last call, and the checks done since (taken).
  std::vector<std::string> Report();
  std::vector<CheckResult> TakeChecks();

  // For tests.
  struct CutView {
    uint32_t mesh_count = 0, runs = 0, entries = 0, capacity = 0;
    uint32_t counters[4] = {};
  };
  bool CutOf(uint64_t fingerprint, CutView* view);
  bool CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes);
  // A group's soup (first triangle, triangle counts per mesh) once decoded.
  bool SoupOf(uint64_t fingerprint, uint32_t* first, std::vector<uint32_t>* mesh_triangles);
  bool Ready(uint64_t fingerprint);  // its BLASes are built
  size_t group_count();
  ID3D12Resource* copies() const { return copies_; }
  ID3D12Resource* work_buffer() const { return work_; }
  ID3D12Resource* soup() const { return soup_; }

 private:
  static constexpr uint32_t kSlots = 1024;              // records in flight
  static constexpr uint32_t kStatusBytes = 64 * 1024;   // status words at the start of the copies and work buffers
  static constexpr uint32_t kQuarantineFrames = 32;
  static constexpr uint64_t kReplacedFrames = 120;      // a replaced group unseen for this long is dropped
  static constexpr uint32_t kBulkBytes = 32u << 20;     // range readbacks in flight

  struct Range {
    uint32_t offset = 0, bytes = 0;
  };
  // First fit over one buffer, 256-byte aligned; freed ranges wait kQuarantineFrames before reuse (a list recorded
  // earlier may still write or read them).
  class Allocator {
   public:
    void Reset(uint32_t start, uint32_t bytes) {
      free_ = {{start, bytes}};
      quarantine_.clear();
    }
    bool Allocate(uint32_t bytes, Range* range);
    void Free(const Range& range, uint64_t frame);
    void Tick(uint64_t frame);
    uint64_t free_bytes() const;

   private:
    void Insert(const Range& range);
    std::vector<Range> free_;
    std::vector<std::pair<uint64_t, Range>> quarantine_;
  };
  struct CopyRequest {
    bool active = false, done = false;
    uint32_t mask = 0, status_word = 0;
    uint32_t destinations[5] = {}, counts[5] = {};
  };
  struct Group {
    uint64_t fingerprint = 0;
    uint64_t first_frame = 0, last_frame = 0, replaced_frame = 0;
    uint32_t global = 0xFFFFFFFFu;
    bool seen[kPassKinds] = {};
    uint32_t counts[kPassKinds][5] = {};
    float origin[3] = {};
    bool has_origin = false, logged = false;
    uint64_t mips_hash = 0;
    CopyRequest copy[kPassKinds];  // culling, LOD, meshlet
    Range copies[kPassKinds][5];   // in copies_ (array 0 = control points)
    uint64_t copied_mips_hash = 0;  // the mips the copy holds
    // Prefabs (PrimitiveInfos +0 first mesh, +4 last mesh), read back once.
    bool prefabs_requested = false, prefabs_known = false;
    std::vector<std::pair<uint32_t, uint32_t>> prefabs;
    // The pipeline below the copies; Restart() drops it all.
    bool cut_recorded = false, cut_done = false;
    Range runs, entries;  // in work_
    uint32_t cut_counters[4] = {};
    survey::DecodeRequest size, decode;  // mode 0 = none
    bool size_done = false, decode_done = false;
    Range mesh_triangles, entry_offsets, mesh_base;  // in work_
    std::vector<uint32_t> triangles;                  // per mesh, read back
    Range soup;                                       // in soup_, in triangles
    uint32_t decode_counters[4] = {};
    bool blas_recorded = false, blas_done = false;
    std::vector<Range> blas;               // per prefab in blas_ (bytes 0: none)
    std::vector<uint64_t> blas_addresses;  // per prefab
    Range scratch;                         // in scratch_, until the builds are done
  };
  enum class SlotState : uint8_t { kFree, kRecorded, kSubmitted, kInFlight };
  enum class Purpose : uint8_t { kSurvey, kCut, kBlas, kCheck };
  struct Bulk {
    enum class What : uint8_t { kPrefabs, kTriangles, kImage } what = What::kPrefabs;
    uint64_t fingerprint = 0;
    uint32_t source_offset = 0;  // the source range's offset when recorded (it must still be the group's)
    Range readback;              // in bulk_
  };
  struct Slot {
    SlotState state = SlotState::kFree;
    Purpose purpose = Purpose::kSurvey;
    PassKind kind = PassKind::kNone;
    uint64_t fingerprint = 0;  // cut slots: the group
    // survey slots: the requests that went in, in order (group, status word: a group's request is replaced when its
    // arrays change, so an outcome counts only for the request it was recorded for)
    std::vector<std::pair<uint64_t, uint32_t>> requests;
    std::vector<Bulk> bulk;
    std::vector<uint64_t> blas_groups;  // BLAS slots: the groups built
    uint32_t check_groups = 0, check_instances = 0, samples_x = 0, samples_y = 0;
    uint64_t frame = 0;
    ID3D12CommandQueue* queue = nullptr;
    uint64_t fence_value = 0;
  };
  struct Queue {
    ID3D12Fence* fence = nullptr;
    uint64_t value = 0;
    std::vector<uint32_t> submitted;  // slots since the last signal
  };
  struct Stats {
    uint64_t surveys[kPassKinds] = {}, no_slot = 0, stale = 0, processed = 0, dropped_slots = 0;
    uint64_t requests_sent = 0, copies_done = 0, mips_recopies = 0, sizes_differ = 0, out_of_range = 0;
    uint64_t no_room = 0, cuts_recorded = 0, cuts_done = 0, sizes_done = 0, decodes_done = 0, blas_built = 0;
    uint64_t groups_new = 0, groups_dropped = 0, checks = 0, check_skipped_touched = 0;
  };

  uint32_t AllocateSlot(Purpose purpose);  // under mutex_; kSlots when none is free
  void Use(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, ListWork::State* state, ListWork::State wanted);
  void Process(uint32_t slot);
  void ProcessSurvey(Slot& s, const survey::SurveyRecord& record);
  void PlanCopy(Group& g, PassKind kind, uint32_t mask);
  void Restart(Group& g);  // drops the cut, size, decode and BLASes (the copies stay)
  void Drop(Group& g);
  void Advance(Group& g);  // plans the next stage once the previous one is done
  void RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work);
  void RecordBlas(ID3D12GraphicsCommandList* list, ListWork* work);
  void RecordCheck(ID3D12GraphicsCommandList* list, ListWork* work);
  bool AddBulk(uint32_t slot, Bulk::What what, uint64_t fingerprint, const Range& source);
  void UpdateWants();

  mutable std::mutex mutex_;
  ID3D12Device* device_ = nullptr;
  ID3D12Device5* device5_ = nullptr;
  Settings settings_;
  ID3D12Resource* copies_ = nullptr;
  ID3D12Resource* work_ = nullptr;
  ID3D12Resource* soup_ = nullptr;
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
  uint32_t copies_bytes_ = 0, work_bytes_ = 0, soup_triangles_ = 0;
  uint64_t blas_bytes_ = 0, scratch_bytes_ = 0;
  uint64_t tlas_size_ = 0, tlas_scratch_size_ = 0;
  Allocator copies_alloc_, work_alloc_, soup_alloc_, blas_alloc_, scratch_alloc_, bulk_alloc_;
  uint32_t next_copy_status_ = 0, next_work_status_ = 0;
  std::vector<Slot> slots_;
  uint32_t next_slot_ = 0;
  std::unordered_map<ID3D12CommandQueue*, Queue> queues_;
  std::unordered_map<uint64_t, Group> groups_;
  std::unordered_map<uint32_t, uint64_t> globals_;  // global slot -> the group last seen there
  uint64_t frame_ = 0;
  std::atomic<bool> wants_[kPassKinds] = {};
  std::atomic<bool> check_wanted_{false};
  bool check_recorded_ = false;  // one check in flight at a time
  Stats stats_, reported_;
  std::vector<std::string> notes_;
  std::vector<CheckResult> checks_;
};

}  // namespace ff7rt::capture
