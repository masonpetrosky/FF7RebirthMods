// The environment capture inside the game (docs/plan.md, "Stage 1 in game: the capture"), with no ReShade in it so
// an offline test can drive it over simulated frames:
// - surveys at the game's culling-chain dispatches (recorded just before the game's own dispatch; the caller puts the
//   game's compute state back) and at its base pass dispatches (recorded at the command list's close), every
//   `survey_every` frames and whenever copies are pending for that pass kind;
// - one record per rendering group, keyed by the fingerprint of its control points; copy requests for the culling,
//   LOD and meshlet passes' arrays into our arena, repeated at that kind's dispatches until a survey reports them done;
// - the GPU cut once a group has all its copies, recorded at the next list close;
// - readbacks: each list's survey records are copied to a readback buffer at its close; when the list is submitted
//   (ReShade's execute event, which comes before the submission) its records are tied to that queue, and at the next
//   present we signal a fence on the queue; a record is read once its fence has passed.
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
  uint32_t arena_mb = 256;
  uint32_t survey_every = 60;  // frames between surveys of every dispatch
};

// What one command list did with us. Lives with the command list (ReShade private data, or the test).
struct ListWork {
  struct Base {
    survey::GameBindings game;
    ID3D12DescriptorHeap* heap = nullptr;
  };
  std::vector<uint32_t> records;  // record slots written in this list
  std::vector<Base> bases;        // base pass dispatches, surveyed at the close
  void Clear() {
    records.clear();
    bases.clear();
  }
};

class Manager {
 public:
  bool Initialize(ID3D12Device* device, const Settings& settings, std::string* error);
  void Shutdown();

  // Cheap: whether this kind of dispatch should be surveyed now.
  bool Wants(PassKind kind) const { return wants_[static_cast<int>(kind)].load(std::memory_order_relaxed); }

  // A culling-chain dispatch is about to run with the game's state set (its descriptor heap bound): records our survey
  // and the pending copies. True when it recorded something; the caller then puts the game's compute root signature,
  // root arguments and pipeline back.
  bool AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game);

  // A base pass dispatch, surveyed at the list's close through `heap`.
  void AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);

  // Just before the list is closed (nothing of the game's follows): the base pass surveys, the cuts due, and the copy
  // of this list's records to the readback buffer. Binds descriptor heaps and leaves our state bound.
  void AtClose(ID3D12GraphicsCommandList* list, ListWork* work);

  // The list is about to be submitted to `queue`; or it was reset without being submitted.
  void AtExecute(ID3D12CommandQueue* queue, ListWork* work);
  void AtReset(ListWork* work);

  // At present: fences for this frame's submissions, the records that are done, the next frame's wishes.
  void AtPresent();

  // Log lines since the last call.
  std::vector<std::string> Report();

  // For tests: a group's cut in the arena (runs: 16 bytes per mesh; entries: uint2 each), when done.
  struct CutView {
    uint32_t mesh_count = 0, runs = 0, entries = 0, capacity = 0;
    uint32_t counters[4] = {};
  };
  bool CutOf(uint64_t fingerprint, CutView* view);
  // For tests: where a kind's array of a group was copied, when its request is done.
  bool CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes);
  size_t group_count();
  ID3D12Resource* arena() const { return arena_; }

 private:
  static constexpr uint32_t kSlots = 1024;  // survey records in flight
  static constexpr uint32_t kStatusBytes = 64 * 1024;
  static constexpr uint32_t kQuarantineFrames = 32;
  static constexpr uint64_t kDropFrames = 1800;  // a group not seen for this long is dropped (30 s at 60 fps)

  struct Request {
    bool active = false, done = false;
    uint32_t mask = 0, status_word = 0;
    uint32_t destinations[5] = {}, counts[5] = {};
    uint32_t attempts = 0;
  };
  struct Range {
    uint32_t offset = 0, bytes = 0;
  };
  struct Group {
    uint64_t fingerprint = 0;
    uint64_t first_frame = 0, last_frame = 0;
    bool seen[kPassKinds] = {};
    uint32_t counts[kPassKinds][5] = {};
    float origin[3] = {};
    uint32_t global_base = 0;
    Request requests[kPassKinds];      // culling, LOD, meshlet copies
    Range copies[kPassKinds][5];       // where each kind's arrays went (array 0 = control points)
    bool cut_due = false, cut_recorded = false, cut_done = false;
    Range runs, entries;
    uint32_t cut_counters[4] = {};
    bool logged = false;
  };
  enum class SlotState : uint8_t { kFree, kRecorded, kSubmitted, kInFlight };
  struct Slot {
    SlotState state = SlotState::kFree;
    bool cut = false;
    PassKind kind = PassKind::kNone;
    uint64_t fingerprint = 0;            // cut slots: the group
    // survey slots: the requests that went in, in order (group, status word: a group's request is replaced when
    // its arrays change, so an outcome counts only for the request it was recorded for)
    std::vector<std::pair<uint64_t, uint32_t>> request_groups;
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
    uint64_t requests_sent = 0, copies_done = 0, sizes_differ = 0, out_of_arena = 0, no_arena = 0;
    uint64_t cuts_recorded = 0, cuts_done = 0, groups_new = 0, groups_dropped = 0;
  };

  uint32_t AllocateSlot();  // under mutex_; kSlots when none is free
  bool AllocateArena(uint32_t bytes, uint32_t* offset);
  void FreeArena(const Range& range);
  void Process(uint32_t slot);
  void PlanRequests(Group& g, PassKind kind);
  void ReleaseCopies(Group& g, PassKind kind);
  void RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work);
  void CutLost(uint32_t slot);  // a cut that will not run: record it again
  void UpdateWants();

  mutable std::mutex mutex_;
  ID3D12Device* device_ = nullptr;
  Settings settings_;
  ID3D12Resource* arena_ = nullptr;
  uint32_t arena_bytes_ = 0;
  ID3D12Resource* survey_ = nullptr;
  ID3D12Resource* readback_ = nullptr;
  uint8_t* readback_bytes_ = nullptr;
  ID3D12Resource* upload_ = nullptr;  // requests, kMaxRequests per slot
  uint8_t* upload_bytes_ = nullptr;
  std::vector<Slot> slots_;
  uint32_t next_slot_ = 0;
  std::vector<Range> free_;  // arena, sorted by offset
  std::vector<std::pair<uint64_t, Range>> quarantine_;
  uint32_t next_status_word_ = 0;
  std::unordered_map<ID3D12CommandQueue*, Queue> queues_;
  std::unordered_map<uint64_t, Group> groups_;
  uint64_t frame_ = 0;
  std::atomic<bool> wants_[kPassKinds] = {};
  Stats stats_, reported_;
  std::vector<std::string> notes_;  // one-off lines for the next report
};

}  // namespace ff7rt::capture
