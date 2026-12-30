// GPU timings, device removal diagnostics and capture reports.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "capture/capture.hpp"
#include "capture/capture_internal.hpp"
#include "capture/capture_manager.hpp"

namespace ff7rt::capture {
using namespace internal;

uint32_t Manager::Impl::BeginTiming(ID3D12GraphicsCommandList* list) {
  if (timestamps_ == nullptr) return kNoWord;
  const uint32_t query = 2 * next_query_;
  next_query_ = (next_query_ + 1) % kQueryPairs;
  list->EndQuery(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, query);
  return query;
}

void Manager::Impl::EndTiming(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t query, uint8_t kind) {
  if (query == kNoWord) return;
  list->EndQuery(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, query + 1);
  work->timings.push_back({query, kind});
}

void Manager::Impl::Note(const std::string& line) {
  if (notes_.size() < kNotesPerWindow) notes_.push_back(line);
  else ++notes_dropped_;
}

// Build 3 (7b): a sun's pass's GPU time as its record comes back. A spike (PassTimes) is noted with the capture's state
// and starts a check now (at most one in kSpikeCheckFrames), so that the check samples the frames of the spike.
void Manager::Impl::SunPassTimed(double ms, uint64_t frame) {
  if (!pass_times_.Add(ms)) return;
  ++stats_.pass_spikes;
  const bool start = settings_.spike_checks && !check_wanted_ && !check_recorded_ && !pending_check_.sampled &&
                     (last_spike_check_ == 0 || frame_ - last_spike_check_ >= kSpikeCheckFrames);
  if (start) {
    check_wanted_ = true;
    last_spike_check_ = frame_;
    ++stats_.spike_checks;
  }
  if (spike_notes_ >= kSpikeNotesPerWindow) return;
  ++spike_notes_;
  uint32_t in_use = 0, building = 0;
  for (const auto& [fp, g] : groups_) {
    in_use += g.active.stage == Stage::kComplete;
    building += g.next.stage != Stage::kNone;
  }
  const Scene& last = scenes_[(scene_next_ + kSceneRegions - 1) % kSceneRegions];
  char line[400];
  snprintf(line, sizeof(line),
           "Spike: the sun's pass took %.2f ms in our frame %llu, the recent passes' median %.2f ms; %s. The capture "
           "then: %zu groups (%u in use, %u building), the last scene %u environment and %u character and prop "
           "instances.",
           ms, static_cast<unsigned long long>(frame), pass_times_.median(),
           start ? "a check started" : "no check (one in flight or lately)", groups_.size(), in_use, building,
           last.environment, last.draws);
  Note(line);
}

const char* Manager::Impl::PathName(uint8_t path) {
  switch (path) {
    case kPathSun:
      return "in the batch at a sun's draw";
    case kPathPresent:
      return "in a batch at a present";
    case kPathCheck:
      return "in a check's own batch";
    default:
      return "in its own list";
  }
}

// A draw ring instance as its batch wrote it (build 3 (7)), and its section now.
std::string Manager::Impl::DescribeRing(const RingInfo& r) const {
  if (r.key == 0) return "an instance no batch wrote";
  char line[560];
  if (r.character == 2) {  // build 3 (5d): a character's BLAS
    const auto c = characters_.find(r.key);
    snprintf(
        line, sizeof(line),
        "a character (its key %016llx) of %u section%s and %u triangles, %s %s, our frame %llu, from list %llu "
        "(%s)",
        static_cast<unsigned long long>(r.key), c != characters_.end() ? c->second.sections : 0u,
        c != characters_.end() && c->second.sections == 1 ? "" : "s", r.triangles,
        r.work == 0   ? "kept"
        : r.work == 1 ? "refit"
                      : "built",
        PathName(r.path), static_cast<unsigned long long>(r.frame), static_cast<unsigned long long>(r.serial),
        c == characters_.end() ? "dropped since" : ("built in our frame " + std::to_string(c->second.built)).c_str());
    return line;
  }
  const auto s = sections_.find(r.key);
  // Session 109: which of the game's passes drew it (a shadow pass draws what the view may not show), and its material.
  char drawn[240] = "";
  if (s != sections_.end()) {
    const auto ago = [&](uint64_t f, char* out, size_t size) {
      if (f == 0) snprintf(out, size, "never");
      else snprintf(out, size, "%llu draw frames ago", static_cast<unsigned long long>(draw_frames_ - f));
    };
    char base[40], shadow[40];
    ago(s->second.last_base, base, sizeof(base));
    ago(s->second.last_shadow, shadow, sizeof(shadow));
    snprintf(drawn, sizeof(drawn),
             "; taken from a base pass %s, from a shadow pass %s; in the game it %s, %s%s; pixel shader %016llx", base,
             shadow, s->second.game_casts ? "casts" : "casts nothing",
             s->second.game_masked ? "cut out by its mask"
             : s->second.may_mask  ? "cut out by a mask we did not find"
                                   : "not cut out",
             s->second.game_masked && s->second.opaque ? " (ours still solid)" : "",
             static_cast<unsigned long long>(s->second.material));
  }
  snprintf(line, sizeof(line), "a %s's section %016llx of %u triangles, %s %s, our frame %llu, from list %llu (%s%s)",
           r.character ? "character" : "prop", static_cast<unsigned long long>(r.key), r.triangles,
           r.work == 0   ? "kept"
           : r.work == 1 ? "refit"
                         : "built",
           PathName(r.path), static_cast<unsigned long long>(r.frame), static_cast<unsigned long long>(r.serial),
           s == sections_.end() ? "dropped since" : ("built in our frame " + std::to_string(s->second.built)).c_str(),
           drawn);
  return line;
}

std::vector<Manager::NamedBuffer> Manager::Impl::NamedBuffers() const {
  std::vector<NamedBuffer> named;
  const auto add = [&](ID3D12Resource* r, const wchar_t* name) {
    if (r != nullptr) named.push_back({r, name});
  };
  add(copies_, L"FF7RT copies");
  add(work_, L"FF7RT work");
  add(soup_, L"FF7RT soup");
  add(soup_uv_, L"FF7RT soup UVs");
  add(masks_, L"FF7RT masks");
  add(albedo_, L"FF7RT albedo tiles");
  add(albedo_records_, L"FF7RT albedo records");
  add(section_albedo_, L"FF7RT section albedo");
  add(records_, L"FF7RT mesh records");
  add(blas_, L"FF7RT BLAS pool");
  add(scratch_, L"FF7RT BLAS scratch");
  add(survey_, L"FF7RT survey records");
  add(readback_, L"FF7RT readback");
  add(bulk_, L"FF7RT bulk readback");
  add(upload_, L"FF7RT upload");
  add(draw_instances_, L"FF7RT draw ring");
  add(stage_, L"FF7RT staging ring");
  add(batch_upload_, L"FF7RT batch upload");
  add(scene_instances_, L"FF7RT scene instances");
  add(scene_tables_, L"FF7RT scene tables");
  add(scene_blocks_, L"FF7RT scene blocks");
  for (ID3D12Resource* t : scene_tlas_) add(t, L"FF7RT scene TLAS");
  add(scene_tlas_scratch_, L"FF7RT scene TLAS scratch");
  add(check_frame_, L"FF7RT check frame");
  return named;
}

// After device removal even a persistent mapping may be unreadable. Never lose the DRED report for it.
static bool ReadCheckpoint(const void* bytes, uint32_t count, survey::SurveyRecord* record) {
  __try {
    return survey::Parse(bytes, count, record);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

std::string Manager::Impl::DecodeCheckpoints() const {
  std::unique_lock lock(mutex_, std::try_to_lock);
  if (!lock || !readback_bytes_) return {};
  std::string text;
  for (uint32_t i = 0; i < kSlots; ++i) {
    const Slot& s = slots_[i];
    if (s.state == SlotState::kFree || !s.decode_mask) continue;
    survey::SurveyRecord record;
    if (!ReadCheckpoint(readback_bytes_ + size_t{i} * survey::kRecordStride, static_cast<uint32_t>(s.requests.size()),
                        &record) ||
        record.kind != s.kind)
      continue;
    for (size_t r = 0; r < s.requests.size(); ++r) {
      if ((s.decode_mask & (1u << r)) == 0) continue;
      const uint32_t* c = record.request_counters[r];
      const uint32_t element = record.request_element[r];
      char line[224];
      snprintf(line, sizeof(line),
               "\n- GPU survey at present %llu slot %u #%zu %s status %u element %u stored %u inactive %u stale %u.",
               static_cast<unsigned long long>(s.frame), i, r, Hex(s.requests[r].first).c_str(),
               record.request_status[r], element, c[2], c[1], c[4]);
      text += line;
    }
  }
  return text;
}

std::string Manager::Impl::DescribeAddress(D3D12_GPU_VIRTUAL_ADDRESS va) {
  const auto narrow = [](const wchar_t* w) {
    std::string s;
    for (; *w != 0; ++w) s += static_cast<char>(*w);
    return s;
  };
  const auto hex = [](uint64_t v) {
    char t[24];
    snprintf(t, sizeof(t), "0x%llx", static_cast<unsigned long long>(v));
    return std::string(t);
  };
  std::string past;
  uint64_t past_by = ~uint64_t{0};
  for (const NamedBuffer& b : NamedBuffers()) {
    const uint64_t base = b.resource->GetGPUVirtualAddress(), size = b.resource->GetDesc().Width;
    if (va >= base + size) {
      if (va - (base + size) < past_by) {
        past_by = va - (base + size);
        past = narrow(b.name);
      }
      continue;
    }
    if (va < base) continue;
    const uint64_t offset = va - base;
    std::string text = "in " + narrow(b.name) + " at " + hex(offset) + " of " + hex(size);
    if (b.resource != blas_ && b.resource != soup_ && b.resource != soup_uv_) return text;
    // Whose range: the lock, if it comes within a second (the device is gone; a thread may hold it).
    std::unique_lock lock(mutex_, std::defer_lock);
    for (int i = 0; i < 100 && !lock.try_lock(); ++i) Sleep(10);
    if (!lock.owns_lock()) return text + " (its owner not looked up: the capture was busy)";
    const bool in_blas = b.resource == blas_;
    const uint64_t at = in_blas ? offset : offset / (b.resource == soup_ ? 36 : 12);  // bytes, or a soup triangle
    const auto within = [&](const Range& r) {
      return r.bytes != 0 && at >= r.offset && at < uint64_t{r.offset} + r.bytes;
    };
    for (const auto& [fingerprint, g] : groups_)
      for (const Generation* gen : {&g.active, &g.next}) {
        const char* which = gen == &g.active ? "in use" : "being built";
        for (size_t p = 0; in_blas && p < gen->blas.size(); ++p)
          if (within(gen->blas[p]))
            return text + ": the BLAS of environment group " + hex(fingerprint) + "'s generation " +
                   std::to_string(gen->serial) + " (" + which + "), prefab " + std::to_string(p);
        for (size_t i = 0; !in_blas && i < gen->soup.size(); ++i)
          if (within(gen->soup[i]))
            return text + ": environment group " + hex(fingerprint) + "'s generation " + std::to_string(gen->serial) +
                   " (" + which + "), its triangle " +
                   std::to_string(at - gen->soup[i].offset + gen->decode.soup.pieces[i].first);
      }
    for (const auto& [key, c] : characters_)
      if (in_blas && (within(c.blas) || within(c.prior)))
        return text + ": " + (within(c.blas) ? "the BLAS" : "the prior BLAS") + " of a character (its key " + hex(key) +
               ", " + std::to_string(c.sections) + " sections, built in our frame " + std::to_string(c.built) + ")";
    for (const auto& [key, s] : sections_) {
      if (in_blas && (within(s.blas) || within(s.prior)))
        return text + ": " + (within(s.blas) ? "the BLAS" : "the prior BLAS") + " of section " + hex(key) + " (" +
               std::to_string(s.triangles) + " triangles, built in our frame " + std::to_string(s.built) + ")";
      if (!in_blas && within(s.soup))
        return text + ": section " + hex(key) + "'s triangle " + std::to_string(at - s.soup.offset);
    }
    return text + ": no live owner (a freed range)";
  }
  return past.empty() ? "not in a buffer of ours"
                      : "not in a buffer of ours (" + hex(past_by) + " bytes past the end of " + past + ")";
}

std::vector<std::string> Manager::Impl::Report() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> lines;
  uint32_t complete = 0, building = 0, rebuilding = 0, waiting = 0, uv_less = 0, finer_kept = 0;
  uint64_t triangles = 0, blas_bytes = 0;
  for (auto& [fp, g] : groups_) {
    const bool in_use = g.active.stage == Stage::kComplete, built = g.next.stage != Stage::kNone;
    complete += in_use;
    uv_less += in_use && g.active.uv_less;
    building += built;
    rebuilding += in_use && built;
    waiting += in_use && !built && (g.mips_hash != g.cuts.considered || g.redo_copy);
    finer_kept += in_use && g.coarser_frame != 0;
    if (in_use)
      for (const uint32_t t : g.active.triangles) triangles += t;
    for (const Range& r : g.active.blas) blas_bytes += r.bytes;
    for (const Range& r : g.next.blas) blas_bytes += r.bytes;
  }
  const Stats& n = stats_;
  const Stats& o = reported_;
  const auto d = [](uint64_t a, uint64_t b) { return static_cast<unsigned long long>(a - b); };
  char line[1500], refused[80] = "";
  if (n.no_room != o.no_room)
    snprintf(refused, sizeof(refused), " (the last: %.1f MB of %s)", refused_bytes_ / 1048576.0, refused_);
  snprintf(line, sizeof(line),
           "Capture: %zu groups (%llu new, %llu dropped; kept out of their slots %u, dropped from them unseen too "
           "long %llu, for room %llu), %u in use, %u building (%u of them rebuilds); %.2f M "
           "triangles in use, BLASes %.0f MB; in use: copies %.1f of %u MB, work %.1f of %u MB, soup %.0f of %u MB, "
           "BLAS memory %.0f of %llu MB, status words %u; UV-less in use %u. This window: surveys culling %llu, LOD "
           "%llu, meshlet %llu, base %llu, shadow mesh %llu (decodes there %llu); rebuilt for their UVs %llu; copy "
           "requests %llu, done %llu "
           "(sizes differ %llu, out of range %llu, no room %llu%s, no status "
           "word %llu, arrays changed %llu); cuts %llu of %llu recorded, sizes %llu, decodes %llu, BLAS builds %llu "
           "(%.2f M triangles, most in a frame %u), compacted %llu (%.1f to %.1f MB), groups in several pieces of the "
           "soup %llu, checks %llu (skipped, depth "
           "touched: %llu); records read %llu "
           "(stale %llu, no free slot %llu, pending after %u presents %llu).",
           groups_.size(), d(n.groups_new, o.groups_new), d(n.groups_dropped, o.groups_dropped), kept_groups_,
           d(n.kept_dropped_age, o.kept_dropped_age), d(n.kept_dropped_room, o.kept_dropped_room), complete, building,
           rebuilding, triangles / 1e6, blas_bytes / 1048576.0, copies_alloc_.in_use() / 1048576.0, copies_bytes_ >> 20,
           work_alloc_.in_use() / 1048576.0, work_bytes_ >> 20,
           (soup_triangles_ - soup_alloc_.free_bytes()) * 36.0 / 1048576.0, (soup_triangles_ * 36u) >> 20,
           (blas_bytes_ - blas_alloc_.free_bytes()) / 1048576.0, static_cast<unsigned long long>(blas_bytes_ >> 20),
           copy_words_.in_use() + work_words_.in_use(), uv_less, d(n.surveys[kC], o.surveys[kC]),
           d(n.surveys[kL], o.surveys[kL]), d(n.surveys[kM], o.surveys[kM]), d(n.surveys[kB], o.surveys[kB]),
           d(n.surveys[kS], o.surveys[kS]), d(n.shadow_decodes, o.shadow_decodes), d(n.uv_rebuilds, o.uv_rebuilds),
           d(n.requests_sent, o.requests_sent), d(n.copies_done, o.copies_done), d(n.sizes_differ, o.sizes_differ),
           d(n.out_of_range, o.out_of_range), d(n.no_room, o.no_room), refused, d(n.no_status, o.no_status),
           d(n.arrays_changed, o.arrays_changed), d(n.cuts_done, o.cuts_done), d(n.cuts_recorded, o.cuts_recorded),
           d(n.sizes_done, o.sizes_done), d(n.decodes_done, o.decodes_done), d(n.blas_built, o.blas_built),
           (n.blas_triangles - o.blas_triangles) / 1e6, builds_.Peak(), d(n.blas_compacted, o.blas_compacted),
           (n.compacted_from - o.compacted_from) / 1048576.0, (n.compacted_to - o.compacted_to) / 1048576.0,
           d(n.soup_shared_out, o.soup_shared_out), d(n.checks, o.checks),
           d(n.check_skipped_touched, o.check_skipped_touched), d(n.processed, o.processed), d(n.stale, o.stale),
           d(n.no_slot, o.no_slot), kQuarantineFrames, d(n.late_slots, o.late_slots));
  lines.push_back(line);
  {  // Build 61 (NoteFit)
    uint32_t absent = 0, fit_drawn = 0;
    for (const auto& [fp, g] : groups_) {
      absent += g.absent;
      fit_drawn += g.fit_drawn;
    }
    snprintf(line, sizeof(line),
             "Groups the game draws no more: out of our scene now %u (this window left %llu, %llu of them at the "
             "game's %llu camera cuts, back %llu; left out of "
             "scenes %llu, per scene and group); drawn where ours fit %u of %zu; fit judgements read %llu, "
             "environment instances they named %llu; the base pass watched (surveyed every frame) %s.",
             absent, d(n.groups_absent, o.groups_absent), d(n.groups_cut, o.groups_cut),
             d(n.camera_cuts, o.camera_cuts), d(n.groups_back, o.groups_back),
             d(n.scene_groups_absent, o.scene_groups_absent), fit_drawn, groups_.size(), d(n.fit_read, o.fit_read),
             d(n.fit_names, o.fit_names), history_.Watching(frame_) ? "now" : "not now");
    lines.push_back(line);
  }
  // Generations in one stage longer than stuck_frames, by what they wait for (session 30: 7 groups building for
  // minutes): copies at a chain pass (and of them, groups that pass never found), the base pass (cut, size, decode),
  // BLAS builds; the first such group in detail.
  uint32_t stuck = 0, copy_waits[3] = {}, never_seen[3] = {}, base_waits = 0, build_waits = 0;
  const Group* first_stuck = nullptr;
  for (const auto& [fp, g] : groups_) {
    const Generation& gen = g.next;
    if (gen.stage == Stage::kNone || frame_ - gen.since < settings_.stuck_frames) continue;
    ++stuck;
    if (first_stuck == nullptr) first_stuck = &g;
    if (gen.stage == Stage::kCopying) {
      for (const int k : {kC, kL, kM}) {
        const bool wanted = !g.copy[k].done && (k != kL || !g.prefabs_known || g.lod_prefabs);
        copy_waits[k - kC] += wanted;
        never_seen[k - kC] += wanted && g.found_frame[k] == 0;
      }
    } else if (gen.stage == Stage::kBuild) {
      ++build_waits;
    } else {
      ++base_waits;
    }
  }
  if (first_stuck != nullptr) {
    static constexpr const char* kStageNames[] = {"none",     "copying",         "cutting", "sizing",
                                                  "decoding", "building BLASes", "complete"};
    const Group& g = *first_stuck;
    // Per pass, how long ago it last found the group: a copy waits for its own pass (session 34: a rebuild waited at
    // the culling pass while the shadow mesh passes alone found the group, out of the main view).
    std::string ago[5];
    const int kinds[5] = {kC, kL, kM, kB, kS};
    for (int i = 0; i < 5; ++i)
      ago[i] = g.found_frame[kinds[i]] == 0 ? "-" : std::to_string(frame_ - g.found_frame[kinds[i]]);
    snprintf(line, sizeof(line),
             "Groups in one stage longer than %u frames: %u, waiting for copies %u (at the culling pass %u, of them "
             "never found there %u; LOD %u, never found %u; meshlet %u, never found %u), for the base pass (cut, size "
             "or decode) %u, for BLAS builds %u. The first: group %016llx %s for %llu frames (a %s), last found by the "
             "culling, LOD, meshlet, base and shadow mesh passes %s %s %s %s %s frames ago (- never).",
             settings_.stuck_frames, stuck, stuck - base_waits - build_waits, copy_waits[0], never_seen[0],
             copy_waits[1], never_seen[1], copy_waits[2], never_seen[2], base_waits, build_waits,
             static_cast<unsigned long long>(g.fingerprint), kStageNames[static_cast<int>(g.next.stage)],
             static_cast<unsigned long long>(frame_ - g.next.since),
             g.active.stage == Stage::kComplete ? "rebuild" : "first build", ago[0].c_str(), ago[1].c_str(),
             ago[2].c_str(), ago[3].c_str(), ago[4].c_str());
    lines.push_back(line);
  }
  // The capture's work runs in many frames: per frame on average. The check's runs once a window: per check.
  // Frames here are presents, those that show a new frame of the game's (frame_clock.hpp).
  const uint64_t frames = std::max<uint64_t>(frame_ - reported_frame_, 1);
  double cpu_us[kCpuKinds];
  for (int k = 0; k < kCpuKinds; ++k) cpu_us[k] = (n.cpu_ns[k] - o.cpu_ns[k]) / 1e3 / frames;
  const uint64_t checks = d(n.checks, o.checks), own_scenes = d(n.checks_own_scene, o.checks_own_scene);
  double gpu_ms[kTimingKinds], gpu_total = 0;
  for (int k = 0; k < kTimingKinds; ++k) {
    const double ms = (n.gpu_ns[k] - o.gpu_ns[k]) / 1e6;
    gpu_total += ms / frames;
    gpu_ms[k] = k == kCheck  ? ms / std::max<uint64_t>(checks, 1)
                : k == kTlas ? ms / std::max<uint64_t>(own_scenes, 1)
                             : ms / frames;
  }
  // The whole frame: the window's wall clock over its presents (none the first window).
  const auto now = std::chrono::steady_clock::now();
  const double window_ms = reported_time_.time_since_epoch().count() == 0
                               ? 0.0
                               : std::chrono::duration<double, std::milli>(now - reported_time_).count();
  reported_time_ = now;
  if (window_ms > 0 && frame_ > reported_frame_) {
    snprintf(line, sizeof(line), "The frame: %.3f ms a present, %.1f presents a second (%llu in %.1f s).",
             window_ms / frames, 1000.0 * frames / window_ms, static_cast<unsigned long long>(frame_ - reported_frame_),
             window_ms / 1000.0);
    lines.push_back(line);
  }
  snprintf(
      line, sizeof(line),
      "GPU time of our work: %.3f ms a present (surveys at the culling chains %.3f, base pass surveys and decodes "
      "%.3f, cuts %.3f, BLAS builds %.3f, characters and props %.3f, scenes at the light draws %.3f, the pixels' "
      "marks %.3f, the sun's pass %.3f, the AO's %.3f, local shadows %.3f, our ambient light's %.3f: its sky %.3f, "
      "rays %.3f, reuse "
      "%.3f, the probes' blend %.3f, their light at the pixels %.3f (the characters' and detail pixels' own %.3f, "
      "the bounce cache's %.3f); our reflections' %.3f: at SampleGI %.3f, at "
      "the composite %.3f; direct light %.3f); per check (%llu this window): depth sample and rays %.3f ms against %u "
      "instances, a scene of its own %.3f ms (%llu checks built one); %llu blocks timed. CPU under the capture's "
      "lock, us a present: "
      "list closes %.1f, light draws %.1f, submissions %.1f, presents %.1f; of them the characters' and props' "
      "sections %.1f (in their batches at the light draws and presents, or in lists processed in themselves).",
      gpu_total, gpu_ms[kChainSurveys], gpu_ms[kBaseSurveys], gpu_ms[kCuts], gpu_ms[kBlasBuilds], gpu_ms[kDraws],
      gpu_ms[kScene], gpu_ms[kMarksPass], gpu_ms[kSunPass], gpu_ms[kAoPass], gpu_ms[kLocalPass],
      gpu_ms[kGiSky] + gpu_ms[kGiRays] + gpu_ms[kGiReuse] + gpu_ms[kGiBlend] + gpu_ms[kGiSample] + gpu_ms[kGiExtra] +
          gpu_ms[kGiCache],
      gpu_ms[kGiSky], gpu_ms[kGiRays], gpu_ms[kGiReuse], gpu_ms[kGiBlend],
      gpu_ms[kGiSample] + gpu_ms[kGiExtra] + gpu_ms[kGiCache], gpu_ms[kGiExtra], gpu_ms[kGiCache],
      gpu_ms[kReflectRays] + gpu_ms[kReflectResolve], gpu_ms[kReflectRays], gpu_ms[kReflectResolve],
      gpu_ms[kDirectLight], checks, gpu_ms[kCheck], last_check_instances_, gpu_ms[kTlas],
      static_cast<unsigned long long>(own_scenes), d(n.gpu_blocks, o.gpu_blocks), cpu_us[kCpuClose], cpu_us[kCpuLight],
      cpu_us[kCpuSubmit], cpu_us[kCpuPresent], cpu_us[kCpuDraws]);
  lines.push_back(line);
  snprintf(line, sizeof(line),
           "Streaming this window: first builds %llu; rebuilds started %llu, done %llu, nothing to rebuild %llu, "
           "left as only coarser %llu (taken later %llu); meshes cut finer %llu, coarser %llu (triangle counts "
           "changed with the same cut: %llu); prefabs rebuilt %llu, kept %llu. Now %u groups with changed mips wait "
           "for a rebuild, %u hold a finer cut than the game's mips give. Characters and props: %llu "
           "sections drawn, %.2f M triangles (no room %llu; triangles out of range %llu, bone rows out of range %llu); "
           "masked %llu (parted into whole and torn triangles %llu, solid as their masks have no hole there %llu; "
           "by their strands too %llu; masks copied %llu, given back %llu, left opaque for want of room "
           "%llu; cut-out props' UVs "
           "copied %llu, not there in time %llu; cut out by the mask of another draw of theirs %llu, left out as built "
           "otherwise in their batch %llu; of a mesh drawn solid too %llu; met from their front alone %llu).",
           d(n.first_builds, o.first_builds), d(n.rebuilds, o.rebuilds), d(n.rebuilds_done, o.rebuilds_done),
           d(n.rebuilds_unchanged, o.rebuilds_unchanged), d(n.rebuilds_held, o.rebuilds_held),
           d(n.coarsenings, o.coarsenings), d(n.meshes_finer, o.meshes_finer), d(n.meshes_coarser, o.meshes_coarser),
           d(n.meshes_unexpected, o.meshes_unexpected), d(n.prefabs_rebuilt, o.prefabs_rebuilt),
           d(n.prefabs_reused, o.prefabs_reused), waiting, finer_kept, d(n.draws, o.draws),
           (n.draw_triangles - o.draw_triangles) / 1e6, d(n.draws_no_room, o.draws_no_room),
           d(n.draw_inactive, o.draw_inactive), d(n.draw_bones_out, o.draw_bones_out),
           d(n.draws_masked, o.draws_masked), d(n.draws_split, o.draws_split), d(n.draws_whole, o.draws_whole),
           d(n.draws_with_strands, o.draws_with_strands), d(n.draw_masks_copied, o.draw_masks_copied),
           d(n.draw_masks_dropped, o.draw_masks_dropped), d(n.draw_masks_no_room, o.draw_masks_no_room),
           d(n.prop_uvs_staged, o.prop_uvs_staged), d(n.prop_uvs_missed, o.prop_uvs_missed),
           d(n.draws_mask_lent, o.draws_mask_lent), d(n.sections_at_odds, o.sections_at_odds),
           d(n.draws_layers, o.draws_layers), d(n.draws_one_sided, o.draws_one_sided));
  lines.push_back(line);
  if (n.same_revisited != o.same_revisited || n.coarser_revisited != o.coarser_revisited) {
    snprintf(line, sizeof(line), "Streaming revisits this window: same cut %llu, coarser %llu.",
             d(n.same_revisited, o.same_revisited), d(n.coarser_revisited, o.coarser_revisited));
    lines.push_back(line);
  }
  if (n.meshlet_draws != o.meshlet_draws || n.meshlet_frames != o.meshlet_frames) {
    snprintf(line, sizeof(line),
             "Opaque LocalVF meshlets this window: %llu sections, %llu list decodes, %llu skipped, "
             "%llu visible triangles, %llu views over capacity. Skipped for mixed views %llu, "
             "allocation %llu.",
             d(n.meshlet_draws, o.meshlet_draws), d(n.meshlet_lists, o.meshlet_lists),
             d(n.meshlet_skipped, o.meshlet_skipped), d(n.meshlet_triangles, o.meshlet_triangles),
             d(n.meshlet_overflows, o.meshlet_overflows), d(n.meshlet_mixed, o.meshlet_mixed),
             d(n.meshlet_space, o.meshlet_space));
    lines.push_back(line);
    snprintf(line, sizeof(line),
             "LocalVF cache this window: %llu views, %llu placed, %llu copies, %llu misses, "
             "%llu built, %llu deferred, %llu invalid, %llu evicted, %.2f MB resident.",
             d(n.meshlet_frames, o.meshlet_frames), d(n.meshlet_placed, o.meshlet_placed),
             d(n.meshlet_copies, o.meshlet_copies), d(n.meshlet_misses, o.meshlet_misses),
             d(n.meshlet_builds, o.meshlet_builds), d(n.meshlet_deferred, o.meshlet_deferred),
             d(n.meshlet_bad, o.meshlet_bad), d(n.meshlet_evicted, o.meshlet_evicted), mesh_bytes_ / 1048576.0);
    lines.push_back(line);
  }
  {
    uint64_t section_triangles = 0, section_blas = 0;
    for (const auto& [key, sec] : sections_) {
      section_triangles += sec.triangles;
      section_blas += sec.blas.bytes;
    }
    size_t bodies = 0;
    for (const auto& [key, c] : characters_) section_blas += c.blas.bytes, bodies += c.body;  // build 3 (5d)
    // The newest scene whose characters and props are chosen (its list submitted).
    const Scene* filled = nullptr;
    for (const Scene& sc : scenes_)
      if (sc.filled && (filled == nullptr || sc.built > filled->built)) filled = &sc;
    const Scene last = filled != nullptr ? *filled : Scene{};
    snprintf(
        line, sizeof(line),
        "Characters and props kept: sections built %llu, refit %llu, kept %llu, waiting for the build budget %llu, "
        "waiting for an unsubmitted list that builds them %llu (with the BLAS before %llu), dropped %llu; %zu kept "
        "now (%.2f M triangles, "
        "BLASes %.0f MB; characters in a BLAS each %zu, %zu of them people or creatures, built %llu, refit %llu, "
        "dropped %llu); draws of another "
        "view than their list's %llu; draws of the shadow passes %llu, of a "
        "character already taken in its frame %llu, of non-casters with no check wanted %llu. Scenes: "
        "environment instances written "
        "%llu, TLASes built %llu (the last: %u environment and %u character and prop instances), with more "
        "character and prop instances than their %u slots %llu; instances left out as copies of one placed before "
        "them in their scene (build 51) %llu in %llu scenes read back, the last %u; with no base "
        "pass $Globals yet %llu, without the environment because the game drew none lately %llu, with its origin "
        "from the game's own buffer %llu, no free table region %llu; character and prop lists submitted after their "
        "view's scene %llu. Checks against the sun's scene %llu, against their own %llu, dropped %llu.",
        d(n.sections_built, o.sections_built), d(n.sections_refit, o.sections_refit),
        d(n.sections_kept, o.sections_kept), d(n.sections_waiting, o.sections_waiting),
        d(n.sections_pending, o.sections_pending), d(n.sections_prior, o.sections_prior),
        d(n.sections_dropped, o.sections_dropped), sections_.size(), section_triangles / 1e6, section_blas / 1048576.0,
        characters_.size(), bodies, d(n.characters_built, o.characters_built),
        d(n.characters_refit, o.characters_refit), d(n.characters_dropped, o.characters_dropped),
        d(n.draws_other_view, o.draws_other_view), d(n.draws_shadow, o.draws_shadow),
        d(n.draws_repeated, o.draws_repeated), d(n.draws_noncasting_left_out, o.draws_noncasting_left_out),
        d(n.scene_environments, o.scene_environments), d(n.scene_tlases, o.scene_tlases), last.environment, last.draws,
        kSceneDrawSlots, d(n.scene_draws_over, o.scene_draws_over), d(n.scene_copies, o.scene_copies),
        d(n.scenes_counted, o.scenes_counted), last_scene_copies_, d(n.scene_no_globals, o.scene_no_globals),
        d(n.scene_environment_undrawn, o.scene_environment_undrawn), d(n.scene_origin_unread, o.scene_origin_unread),
        d(n.scene_no_tables, o.scene_no_tables), d(n.late_draw_lists, o.late_draw_lists),
        d(n.checks_sun_scene, o.checks_sun_scene), d(n.checks_own_scene, o.checks_own_scene),
        d(n.checks_no_scene, o.checks_no_scene));
    lines.push_back(line);
    const EnvironmentRead& e = environment_reads_[environment_read_];
    snprintf(
        line, sizeof(line),
        "The environment in the scenes: the last read back held %u of the %u control points large enough on screen "
        "for the game to draw (of %u in %u groups), in room for %u of at most %u. The most the least size was "
        "raised this window for want of room %.1f times; groups left out for want of room in the table %llu.",
        e.placed, e.wanted, e.points, e.groups, e.room, settings_.max_instances,
        std::exp2(0.5 * (std::max(environment_step_, 1u) - 1)), d(n.scene_groups_left_out, o.scene_groups_left_out));
    lines.push_back(line);
    environment_step_ = 0;
    snprintf(line, sizeof(line),
             "Batches: character and prop draws kept for their view's batch %llu; batches at a sun's draw %llu, at a "
             "present %llu, for a check's own scene %llu; lists processed in themselves %llu; kept draws dropped %llu. "
             "Lists whose own draws before their light draw were staged and batched there %llu (draws left for the "
             "close, their descriptors in another heap %llu). "
             "Staged at the closes: %llu draws, %.1f MB; draws left out unstaged %llu; bone rows learned %llu times, "
             "known for %zu sections. Batches left out for want of room: %llu; their builds took turns in the "
             "scratch %llu times.",
             d(n.draws_kept, o.draws_kept), d(n.batches_sun, o.batches_sun), d(n.batches_present, o.batches_present),
             d(n.batches_check, o.batches_check), d(n.draw_lists_in_place, o.draw_lists_in_place),
             d(n.draws_kept_dropped, o.draws_kept_dropped), d(n.draw_lists_at_light, o.draw_lists_at_light),
             d(n.draws_other_heap, o.draws_other_heap), d(n.draws_staged, o.draws_staged),
             (n.stage_bytes - o.stage_bytes) / 1048576.0, d(n.draws_unstaged, o.draws_unstaged),
             d(n.bone_rows_learned, o.bone_rows_learned), bone_rows_.size(), d(n.batches_refused, o.batches_refused),
             d(n.scratch_turns, o.scratch_turns));
    lines.push_back(line);
    snprintf(line, sizeof(line),
             "Guards (build 3 (7)): triangles none of their mesh's, left out: characters' %llu, props' %llu; "
             "instances with a transform far from a rigid one, placed nowhere: %llu; the environment's control points "
             "no rigid placement, placed nowhere: %llu; checks that named the instances behind ours nearer: %llu.",
             d(n.guarded_character_triangles, o.guarded_character_triangles),
             d(n.guarded_prop_triangles, o.guarded_prop_triangles), d(n.guarded_instances, o.guarded_instances),
             d(n.guarded_control_points, o.guarded_control_points), d(n.checks_named, o.checks_named));
    lines.push_back(line);
  }
  {
    snprintf(line, sizeof(line),
             "Stale decodes (build 3 (7c)): dropped %llu (%llu triangles of meshlets not what their cut and sizes "
             "saw; entries sized past one meshlet, left unwritten, %llu); decodes taken as done without their "
             "counters %llu. Given up before their decode, the game holding a mip of their cut no more, %llu (%llu "
             "meshes); mips changed with nothing lost %llu; given up out of view %llu.",
             d(n.stale_decodes, o.stale_decodes), d(n.stale_triangles, o.stale_triangles),
             d(n.sized_past_meshlet, o.sized_past_meshlet), d(n.decodes_unchecked, o.decodes_unchecked),
             d(n.generations_lost, o.generations_lost), d(n.meshes_lost, o.meshes_lost),
             d(n.tables_moved, o.tables_moved), d(n.rebuilds_parted, o.rebuilds_parted));
    lines.push_back(line);
  }
  {
    const PassTimes::Window w = pass_times_.TakeWindow();
    snprintf(line, sizeof(line),
             "The sun's pass this window (build 3 (7b)): %zu timed, median %.3f ms, the slowest %.3f ms, over 1 ms "
             "%zu; spikes %llu, checks they started %llu.",
             w.count, w.median, w.slowest, w.over_1ms, d(n.pass_spikes, o.pass_spikes),
             d(n.spike_checks, o.spike_checks));
    lines.push_back(line);
  }
  uint32_t masked_groups = 0, albedo_groups = 0;
  for (const auto& [fp, g] : groups_) {
    masked_groups += g.masks.seen_frame != 0 && frame_ - g.masks.seen_frame <= kCaptureSeenFrames;
    albedo_groups += g.albedo.seen_frame != 0 && frame_ - g.albedo.seen_frame <= kCaptureSeenFrames;
  }
  snprintf(line, sizeof(line),
           "Masks this window: masked prepass surveys %llu, groups it found lately %u; rounds %llu (in a list that "
           "drew their group %llu, claimed materials %llu), materials captured: masked %llu, opaque %llu, "
           "transparent %llu, not planned for want of room %llu; pool slots in use %u of %u, refined %llu, short "
           "rounds %llu; dispatches past a list's room %llu.",
           d(n.surveys[Index(PassKind::kMasked)], o.surveys[Index(PassKind::kMasked)]), masked_groups,
           d(n.mask_rounds, o.mask_rounds), d(n.mask_rounds_found, o.mask_rounds_found),
           d(n.mask_rounds_claimed, o.mask_rounds_claimed), d(n.masks_masked, o.masks_masked),
           d(n.masks_opaque, o.masks_opaque), d(n.masks_transparent, o.masks_transparent),
           d(n.masks_no_room, o.masks_no_room), static_cast<unsigned>(mask_alloc_.in_use() / 256),
           std::min<uint32_t>(settings_.mask_slots, 4096), d(n.masks_refined, o.masks_refined),
           d(n.mask_rounds_partial, o.mask_rounds_partial), d(n.masks_not_kept, o.masks_not_kept));
  lines.push_back(line);
  snprintf(line, sizeof(line),
           "Albedo this window (stage 4): base pass surveys of the materials %llu, groups they found lately %u; rounds "
           "%llu (in a list that drew their group %llu, claimed materials %llu), materials captured: with a tile %llu, "
           "without a colour tile %llu, not "
           "planned for want of room %llu; tiles in use %u of %u, short rounds %llu. Sections: slots taken %llu "
           "(without room %llu), "
           "cleared %llu, in use %u of %u; scenes that sampled %llu; sections without a mesh record %llu.",
           d(n.surveys[Index(PassKind::kAlbedo)], o.surveys[Index(PassKind::kAlbedo)]), albedo_groups,
           d(n.albedo_rounds, o.albedo_rounds), d(n.albedo_rounds_found, o.albedo_rounds_found),
           d(n.albedo_rounds_claimed, o.albedo_rounds_claimed), d(n.albedo_tiles, o.albedo_tiles),
           d(n.albedo_none, o.albedo_none), d(n.albedo_no_room, o.albedo_no_room),
           static_cast<unsigned>(albedo_alloc_.in_use() / 256), albedo_tiles_,
           d(n.albedo_rounds_partial, o.albedo_rounds_partial), d(n.section_slots_taken, o.section_slots_taken),
           d(n.section_no_room, o.section_no_room), d(n.section_resets, o.section_resets),
           static_cast<unsigned>(section_alloc_.in_use() / 256), section_slots_,
           d(n.section_samplings, o.section_samplings), d(n.draw_records_no_room, o.draw_records_no_room));
  lines.push_back(line);
  for (auto& [fp, g] : groups_) {
    if (g.logged || g.found_frame[kC] == 0 || !g.has_origin) continue;
    g.logged = true;
    snprintf(line, sizeof(line),
             "New group %s (global %u): %u control points, %u prefabs, %u meshes, %u meshlets (pool %u), %u "
             "vertices; origin %.0f %.0f %.0f; least size %.2g.",
             Hex(fp).c_str(), g.global, g.counts[kC][0], g.counts[kC][1], g.counts[kC][2], g.counts[kM][1],
             g.counts[g.found_frame[kB] != 0 ? kB : kS][1], g.counts[g.found_frame[kB] != 0 ? kB : kS][4] / 3,
             g.origin[0], g.origin[1], g.origin[2], g.least_size);
    lines.push_back(line);
  }
  for (std::string& note : decode_notes_) lines.push_back(std::move(note));
  decode_notes_.clear();
  if (decode_notes_dropped_ != 0)
    lines.push_back("(" + std::to_string(decode_notes_dropped_) + " more decode matches this window.)");
  decode_notes_dropped_ = 0;
  for (std::string& note : notes_) lines.push_back(std::move(note));
  notes_.clear();
  if (notes_dropped_ != 0) lines.push_back("(" + std::to_string(notes_dropped_) + " more group notes this window.)");
  notes_dropped_ = 0;
  builds_.ResetPeak();
  late_notes_ = 0;
  guard_notes_ = 0;
  spike_notes_ = 0;
  reported_ = stats_;
  reported_frame_ = frame_;
  return lines;
}

}  // namespace ff7rt::capture
