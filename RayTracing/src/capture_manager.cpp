// SPDX-License-Identifier: MIT

#include "capture_manager.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "capture.hpp"
#include "compute.hpp"

namespace ff7rt::capture {
namespace {

int Index(PassKind kind) { return static_cast<int>(kind); }

// The arrays each kind copies (bit a; 0 = the control points, taken from the culling pass only).
uint32_t CopyMask(PassKind kind) {
  switch (kind) {
    case PassKind::kCulling: return 0b1111;  // control points, primitive infos, mesh infos, resident mips
    case PassKind::kLod: return 0b110;       // LOD groups, hierarchy nodes
    case PassKind::kMeshlet: return 0b110;   // cull data, group indices
    default: return 0;
  }
}

ID3D12Resource* MakeBuffer(ID3D12Device* device, D3D12_HEAP_TYPE type, uint64_t bytes, D3D12_RESOURCE_FLAGS flags,
                           D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = type;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = bytes;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
  ID3D12Resource* r = nullptr;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r))))
    return nullptr;
  return r;
}

std::string Hex(uint64_t v) {
  char text[24];
  snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
  return text;
}

constexpr uint32_t kRequestRegion = survey::kMaxRequests * survey::kRequestBytes;

}  // namespace

bool Manager::Initialize(ID3D12Device* device, const Settings& settings, std::string* error) {
  device_ = device;
  settings_ = settings;
  if (!survey::Initialize(device, error) || !capture::Initialize(device, error)) return false;
  arena_bytes_ = std::min<uint32_t>(settings.arena_mb, 4095) << 20;
  arena_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, arena_bytes_, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_COMMON);
  survey_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kSlots} * survey::kRecordStride,
                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  readback_ = MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kSlots} * survey::kRecordStride,
                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  upload_ = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kSlots} * kRequestRegion, D3D12_RESOURCE_FLAG_NONE,
                       D3D12_RESOURCE_STATE_GENERIC_READ);
  if (arena_ == nullptr || survey_ == nullptr || readback_ == nullptr || upload_ == nullptr) {
    *error = "the capture's buffers could not be created";
    return false;
  }
  if (FAILED(readback_->Map(0, nullptr, reinterpret_cast<void**>(&readback_bytes_))) ||
      FAILED(upload_->Map(0, nullptr, reinterpret_cast<void**>(&upload_bytes_)))) {
    *error = "the capture's readback or upload buffer could not be mapped";
    return false;
  }
  slots_.assign(kSlots, Slot{});
  free_ = {{kStatusBytes, arena_bytes_ - kStatusBytes}};
  for (auto& w : wants_) w = true;  // survey everything in the first frame
  wants_[0] = false;
  return true;
}

void Manager::Shutdown() {
  std::lock_guard lock(mutex_);
  for (auto& [queue, q] : queues_) compute::Release(q.fence);
  queues_.clear();
  for (ID3D12Resource* r : {arena_, survey_, readback_, upload_}) compute::Release(r);
  arena_ = survey_ = readback_ = upload_ = nullptr;
  readback_bytes_ = upload_bytes_ = nullptr;
  groups_.clear();
}

uint32_t Manager::AllocateSlot() {
  for (uint32_t i = 0; i < kSlots; ++i) {
    const uint32_t slot = (next_slot_ + i) % kSlots;
    if (slots_[slot].state != SlotState::kFree) continue;
    next_slot_ = (slot + 1) % kSlots;
    slots_[slot] = Slot{};
    slots_[slot].state = SlotState::kRecorded;
    slots_[slot].frame = frame_;
    memset(readback_bytes_ + size_t{slot} * survey::kRecordStride, 0, survey::kRecordStride);  // not arrived = zeros
    return slot;
  }
  ++stats_.no_slot;
  return kSlots;
}

bool Manager::AllocateArena(uint32_t bytes, uint32_t* offset) {
  bytes = (bytes + 255) & ~255u;
  if (bytes == 0) {
    *offset = kStatusBytes;  // nothing is written there
    return true;
  }
  for (auto it = free_.begin(); it != free_.end(); ++it) {
    if (it->bytes < bytes) continue;
    *offset = it->offset;
    it->offset += bytes;
    it->bytes -= bytes;
    if (it->bytes == 0) free_.erase(it);
    return true;
  }
  return false;
}

void Manager::FreeArena(const Range& range) {
  const uint32_t bytes = (range.bytes + 255) & ~255u;
  if (bytes == 0) return;
  auto it = std::lower_bound(free_.begin(), free_.end(), range.offset,
                             [](const Range& r, uint32_t offset) { return r.offset < offset; });
  it = free_.insert(it, Range{range.offset, bytes});
  if (it + 1 != free_.end() && it->offset + it->bytes == (it + 1)->offset) {
    it->bytes += (it + 1)->bytes;
    free_.erase(it + 1);
  }
  if (it != free_.begin() && (it - 1)->offset + (it - 1)->bytes == it->offset) {
    (it - 1)->bytes += it->bytes;
    free_.erase(it);
  }
}

void Manager::ReleaseCopies(Group& g, PassKind kind) {
  const int k = Index(kind);
  for (Range& r : g.copies[k]) {
    if (r.bytes != 0) quarantine_.push_back({frame_, r});
    r = Range{};
  }
  g.requests[k] = Request{};
  if (g.cut_recorded || g.cut_done || g.cut_due) {
    if (g.runs.bytes != 0) quarantine_.push_back({frame_, g.runs});
    if (g.entries.bytes != 0) quarantine_.push_back({frame_, g.entries});
    g.runs = g.entries = Range{};
    g.cut_due = g.cut_recorded = g.cut_done = false;
  }
}

void Manager::PlanRequests(Group& g, PassKind kind) {
  const int k = Index(kind);
  Request& r = g.requests[k];
  const uint32_t mask = CopyMask(kind);
  if (next_status_word_ >= kStatusBytes / 4) {
    ++stats_.no_arena;
    return;
  }
  for (uint32_t a = 0; a <= survey::ArrayCount(kind); ++a) {
    if ((mask >> a & 1) == 0) continue;
    const uint64_t bytes = uint64_t{g.counts[k][a]} * survey::DwordsPerElement(kind, a) * 4;
    uint32_t offset = 0;
    if (bytes > arena_bytes_ || !AllocateArena(static_cast<uint32_t>(bytes), &offset)) {
      ++stats_.no_arena;
      ReleaseCopies(g, kind);
      return;
    }
    g.copies[k][a] = {offset, static_cast<uint32_t>(bytes)};
    r.destinations[a] = offset;
    r.counts[a] = g.counts[k][a];
  }
  r.mask = mask;
  r.status_word = 4 * next_status_word_++;
  r.active = true;
  r.done = false;
}

bool Manager::AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game) {
  std::lock_guard lock(mutex_);
  const int k = Index(game.kind);
  if (readback_bytes_ == nullptr || !wants_[k]) return false;
  const uint32_t slot = AllocateSlot();
  if (slot == kSlots) return false;
  Slot& s = slots_[slot];
  s.kind = game.kind;
  uint8_t* requests = upload_bytes_ + size_t{slot} * kRequestRegion;
  for (auto& [fp, g] : groups_) {
    Request& r = g.requests[k];
    if (!r.active || r.done || s.request_groups.size() == survey::kMaxRequests) continue;
    survey::WriteRequest(requests + s.request_groups.size() * survey::kRequestBytes, fp, r.mask, r.status_word,
                         r.destinations, r.counts);
    s.request_groups.push_back({fp, r.status_word});
    ++r.attempts;
  }
  survey::Outputs out;
  out.survey = survey_->GetGPUVirtualAddress();
  out.survey_offset = slot * survey::kRecordStride;
  out.arena = arena_->GetGPUVirtualAddress();
  out.arena_bytes = arena_bytes_;
  out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;
  out.request_count = static_cast<uint32_t>(s.request_groups.size());
  survey::Record(list, game, out);
  work->records.push_back(slot);
  ++stats_.surveys[k];
  stats_.requests_sent += s.request_groups.size();
  return true;
}

void Manager::AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap) {
  if (work->bases.size() < 32) work->bases.push_back({game, heap});
}

void Manager::RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work) {
  const int c = Index(PassKind::kCulling), l = Index(PassKind::kLod), m = Index(PassKind::kMeshlet);
  CutInputs in;
  in.mesh_count = g.counts[c][2];
  in.mip_count = g.counts[c][3];
  in.node_count = g.counts[l][2];
  in.lod_group_count = g.counts[l][1];
  in.index_count = g.counts[m][2];
  in.meshlet_count = g.counts[m][1];
  const uint32_t capacity = std::max<uint32_t>(in.meshlet_count, 1);
  if (g.runs.bytes == 0) {
    uint32_t runs = 0, entries = 0;
    if (!AllocateArena(16 * std::max<uint32_t>(in.mesh_count, 1), &runs)) {
      ++stats_.no_arena;
      return;
    }
    if (!AllocateArena(8 * capacity, &entries)) {
      FreeArena({runs, 16 * std::max<uint32_t>(in.mesh_count, 1)});
      ++stats_.no_arena;
      return;
    }
    g.runs = {runs, 16 * std::max<uint32_t>(in.mesh_count, 1)};
    g.entries = {entries, 8 * capacity};
  }
  const uint32_t slot = AllocateSlot();
  if (slot == kSlots) return;
  const D3D12_GPU_VIRTUAL_ADDRESS arena = arena_->GetGPUVirtualAddress();
  in.mesh_infos = arena + g.copies[c][2].offset;
  in.current_mips = arena + g.copies[c][3].offset;
  in.nodes = arena + g.copies[l][2].offset;
  in.lod_groups = arena + g.copies[l][1].offset;
  in.group_indices = arena + g.copies[m][2].offset;
  in.cull_data = arena + g.copies[m][1].offset;
  CutOutputs out;
  out.meshes = arena + g.runs.offset;
  out.meshlets = arena + g.entries.offset;
  out.counters = survey_->GetGPUVirtualAddress() + uint64_t{slot} * survey::kRecordStride + 64;
  out.capacity = capacity;
  out.marker = 0xC0700000u | slot;
  capture::RecordCut(list, in, out);
  slots_[slot].cut = true;
  slots_[slot].fingerprint = g.fingerprint;
  work->records.push_back(slot);
  g.cut_recorded = true;
  g.cut_due = false;
  ++stats_.cuts_recorded;
}

void Manager::AtClose(ID3D12GraphicsCommandList* list, ListWork* work) {
  std::lock_guard lock(mutex_);
  if (readback_bytes_ == nullptr) return;
  ID3D12DescriptorHeap* bound = nullptr;
  const int b = Index(PassKind::kBase);
  for (const ListWork::Base& base : work->bases) {
    const uint32_t slot = AllocateSlot();
    if (slot == kSlots) break;
    slots_[slot].kind = PassKind::kBase;
    if (base.heap != bound) {
      ID3D12DescriptorHeap* heaps[] = {base.heap};
      list->SetDescriptorHeaps(1, heaps);
      bound = base.heap;
    }
    survey::Outputs out;
    out.survey = survey_->GetGPUVirtualAddress();
    out.survey_offset = slot * survey::kRecordStride;
    out.arena = arena_->GetGPUVirtualAddress();
    out.arena_bytes = arena_bytes_;
    out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;  // none for the base pass
    out.request_count = 0;
    survey::Record(list, base.game, out);
    work->records.push_back(slot);
    ++stats_.surveys[b];
  }
  work->bases.clear();
  for (auto& [fp, g] : groups_)
    if (g.cut_due && !g.cut_recorded) RecordCut(list, g, work);
  if (work->records.empty()) return;
  compute::Transition(list, survey_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  for (const uint32_t slot : work->records)
    list->CopyBufferRegion(readback_, uint64_t{slot} * survey::kRecordStride, survey_,
                           uint64_t{slot} * survey::kRecordStride, survey::kRecordBytes);
}

void Manager::AtExecute(ID3D12CommandQueue* queue, ListWork* work) {
  std::lock_guard lock(mutex_);
  if (!work->records.empty()) {
    Queue& q = queues_[queue];
    if (q.fence == nullptr && FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&q.fence)))) {
      for (const uint32_t slot : work->records) slots_[slot].state = SlotState::kFree;
    } else {
      for (const uint32_t slot : work->records) {
        slots_[slot].state = SlotState::kSubmitted;
        slots_[slot].queue = queue;
        q.submitted.push_back(slot);
      }
    }
  }
  work->Clear();
}

void Manager::CutLost(uint32_t slot) {
  if (!slots_[slot].cut) return;
  const auto it = groups_.find(slots_[slot].fingerprint);
  if (it == groups_.end() || it->second.cut_done) return;
  it->second.cut_recorded = false;
  it->second.cut_due = it->second.runs.bytes != 0;
}

void Manager::AtReset(ListWork* work) {
  std::lock_guard lock(mutex_);
  for (const uint32_t slot : work->records) {
    if (slots_[slot].state != SlotState::kRecorded) continue;
    CutLost(slot);
    slots_[slot].state = SlotState::kFree;
  }
  work->Clear();
}

void Manager::Process(uint32_t slot) {
  Slot& s = slots_[slot];
  const uint8_t* bytes = readback_bytes_ + size_t{slot} * survey::kRecordStride;
  ++stats_.processed;
  if (s.cut) {
    const auto it = groups_.find(s.fingerprint);
    if (it == groups_.end()) return;
    Group& g = it->second;
    uint32_t counters[5];
    memcpy(counters, bytes + 64, sizeof(counters));
    if (counters[4] != (0xC0700000u | slot)) {
      ++stats_.stale;
      CutLost(slot);
      return;
    }
    memcpy(g.cut_counters, counters, 16);
    g.cut_done = true;
    ++stats_.cuts_done;
    char line[256];
    snprintf(line, sizeof(line),
             "Group %s cut: %u meshes, %u meshlets (meshes that did not fit %u, with a bad reference %u, deepest "
             "stack %u).",
             Hex(g.fingerprint).c_str(), g.counts[Index(PassKind::kCulling)][2], counters[0], counters[1],
             counters[2], counters[3]);
    notes_.push_back(line);
    return;
  }
  survey::SurveyRecord record;
  if (!survey::Parse(bytes, static_cast<uint32_t>(s.request_groups.size()), &record) || record.kind != s.kind) {
    ++stats_.stale;
    return;
  }
  const int k = Index(s.kind);
  for (uint32_t e = 0; e < survey::kElements; ++e) {
    const survey::ElementInfo& info = record.elements[e];
    if (!info.referenced || info.fingerprint == 0) continue;
    auto [it, inserted] = groups_.try_emplace(info.fingerprint);
    Group& g = it->second;
    if (inserted) {
      g.fingerprint = info.fingerprint;
      g.first_frame = frame_;
      ++stats_.groups_new;
    }
    g.last_frame = frame_;
    const uint32_t arrays = survey::ArrayCount(s.kind);
    bool changed = false;
    for (uint32_t a = 0; a <= arrays; ++a) changed |= g.seen[k] && g.counts[k][a] != info.count[a];
    if (changed) {
      notes_.push_back("Group " + Hex(g.fingerprint) + " changed its " + PassName(s.kind) + " arrays: copied again.");
      ReleaseCopies(g, s.kind);
    }
    for (uint32_t a = 0; a <= arrays; ++a) g.counts[k][a] = info.count[a];
    g.seen[k] = true;
    if (s.kind == PassKind::kBase) {
      memcpy(g.origin, info.origin, sizeof(g.origin));
      g.global_base = record.group_base + e;
    }
    if (CopyMask(s.kind) != 0 && !g.requests[k].active) PlanRequests(g, s.kind);
  }
  for (size_t i = 0; i < s.request_groups.size(); ++i) {
    const auto it = groups_.find(s.request_groups[i].first);
    if (it == groups_.end()) continue;
    Request& r = it->second.requests[k];
    if (r.status_word != s.request_groups[i].second) continue;  // an earlier request of this group
    switch (record.request_status[i]) {
      case survey::kCopied:
      case survey::kAlreadyDone:
        if (r.active && !r.done) {
          r.done = true;
          ++stats_.copies_done;
        }
        break;
      case survey::kSizesDiffer: ++stats_.sizes_differ; break;
      case survey::kOutOfArena:
        ++stats_.out_of_arena;
        r.active = false;
        break;
      default: break;
    }
  }
  for (auto& [fp, g] : groups_) {
    const bool copied = g.requests[Index(PassKind::kCulling)].done && g.requests[Index(PassKind::kLod)].done &&
                        g.requests[Index(PassKind::kMeshlet)].done;
    if (copied && !g.cut_due && !g.cut_recorded && !g.cut_done) g.cut_due = true;
    if (!g.logged && g.seen[Index(PassKind::kCulling)] && g.seen[Index(PassKind::kBase)]) {
      g.logged = true;
      char line[320];
      snprintf(line, sizeof(line),
               "New group %s (global %u): %u control points, %u prefabs, %u meshes, %u meshlets (pool %u), %u "
               "vertices; origin %.0f %.0f %.0f.",
               Hex(fp).c_str(), g.global_base, g.counts[Index(PassKind::kCulling)][0],
               g.counts[Index(PassKind::kCulling)][1], g.counts[Index(PassKind::kCulling)][2],
               g.counts[Index(PassKind::kMeshlet)][1], g.counts[Index(PassKind::kBase)][1],
               g.counts[Index(PassKind::kBase)][4] / 3, g.origin[0], g.origin[1], g.origin[2]);
      notes_.push_back(line);
    }
  }
}

void Manager::UpdateWants() {
  const bool everything = settings_.survey_every != 0 && frame_ % settings_.survey_every == 0;
  bool pending[kPassKinds] = {};
  for (auto& [fp, g] : groups_)
    for (int k = 1; k < kPassKinds; ++k) pending[k] |= g.requests[k].active && !g.requests[k].done;
  for (int k = 1; k < kPassKinds; ++k) wants_[k] = everything || pending[k];
}

void Manager::AtPresent() {
  std::lock_guard lock(mutex_);
  if (readback_bytes_ == nullptr) return;
  ++frame_;
  for (auto& [queue, q] : queues_) {
    if (q.submitted.empty()) continue;
    ++q.value;
    queue->Signal(q.fence, q.value);
    for (const uint32_t slot : q.submitted) {
      slots_[slot].state = SlotState::kInFlight;
      slots_[slot].fence_value = q.value;
    }
    q.submitted.clear();
  }
  for (uint32_t i = 0; i < kSlots; ++i) {
    Slot& s = slots_[i];
    if (s.state == SlotState::kInFlight) {
      const auto q = queues_.find(s.queue);
      if (q == queues_.end() || q->second.fence->GetCompletedValue() < s.fence_value) continue;
      Process(i);
      s.state = SlotState::kFree;
    } else if (s.state == SlotState::kRecorded && frame_ - s.frame > 600) {
      CutLost(i);
      s.state = SlotState::kFree;  // recorded but never submitted
      ++stats_.dropped_slots;
    }
  }
  for (auto it = quarantine_.begin(); it != quarantine_.end();) {
    if (frame_ - it->first < kQuarantineFrames) {
      ++it;
      continue;
    }
    FreeArena(it->second);
    it = quarantine_.erase(it);
  }
  for (auto it = groups_.begin(); it != groups_.end();) {
    if (frame_ - it->second.last_frame < kDropFrames) {
      ++it;
      continue;
    }
    for (int k = 1; k < kPassKinds; ++k) ReleaseCopies(it->second, static_cast<PassKind>(k));
    ++stats_.groups_dropped;
    it = groups_.erase(it);
  }
  UpdateWants();
}

std::vector<std::string> Manager::Report() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> lines;
  uint32_t copied = 0, cut = 0;
  for (auto& [fp, g] : groups_) {
    copied += g.requests[1].done && g.requests[2].done && g.requests[3].done;
    cut += g.cut_done;
  }
  uint64_t free_bytes = 0;
  for (const Range& r : free_) free_bytes += r.bytes;
  const Stats& n = stats_;
  const Stats& o = reported_;
  char line[640];
  snprintf(line, sizeof(line),
           "Capture: %zu groups (%llu new, %llu dropped), %u with all copies, %u cut; arena %.1f of %u MB in use. "
           "This window: surveys culling %llu, LOD %llu, meshlet %llu, base %llu; copy requests %llu, done %llu (sizes "
           "differ %llu, outside the arena %llu, no room %llu); cuts recorded %llu, done %llu; records read %llu "
           "(stale %llu, no free slot %llu, never submitted %llu).",
           groups_.size(), static_cast<unsigned long long>(n.groups_new - o.groups_new),
           static_cast<unsigned long long>(n.groups_dropped - o.groups_dropped), copied, cut,
           (arena_bytes_ - kStatusBytes - free_bytes) / 1048576.0, arena_bytes_ >> 20,
           static_cast<unsigned long long>(n.surveys[1] - o.surveys[1]),
           static_cast<unsigned long long>(n.surveys[2] - o.surveys[2]),
           static_cast<unsigned long long>(n.surveys[3] - o.surveys[3]),
           static_cast<unsigned long long>(n.surveys[4] - o.surveys[4]),
           static_cast<unsigned long long>(n.requests_sent - o.requests_sent),
           static_cast<unsigned long long>(n.copies_done - o.copies_done),
           static_cast<unsigned long long>(n.sizes_differ - o.sizes_differ),
           static_cast<unsigned long long>(n.out_of_arena - o.out_of_arena),
           static_cast<unsigned long long>(n.no_arena - o.no_arena),
           static_cast<unsigned long long>(n.cuts_recorded - o.cuts_recorded),
           static_cast<unsigned long long>(n.cuts_done - o.cuts_done),
           static_cast<unsigned long long>(n.processed - o.processed),
           static_cast<unsigned long long>(n.stale - o.stale), static_cast<unsigned long long>(n.no_slot - o.no_slot),
           static_cast<unsigned long long>(n.dropped_slots - o.dropped_slots));
  lines.push_back(line);
  for (std::string& note : notes_) lines.push_back(std::move(note));
  notes_.clear();
  reported_ = stats_;
  return lines;
}

bool Manager::CutOf(uint64_t fingerprint, CutView* view) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || !it->second.cut_done) return false;
  const Group& g = it->second;
  view->mesh_count = g.counts[Index(PassKind::kCulling)][2];
  view->runs = g.runs.offset;
  view->entries = g.entries.offset;
  view->capacity = g.entries.bytes / 8;
  memcpy(view->counters, g.cut_counters, sizeof(view->counters));
  return true;
}

bool Manager::CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  const int k = Index(kind);
  if (it == groups_.end() || !it->second.requests[k].done || array > 4) return false;
  *offset = it->second.copies[k][array].offset;
  *bytes = it->second.copies[k][array].bytes;
  return true;
}

size_t Manager::group_count() {
  std::lock_guard lock(mutex_);
  return groups_.size();
}

}  // namespace ff7rt::capture
