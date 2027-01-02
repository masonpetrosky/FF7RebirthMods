// The CPU-side state of draw capture and GPU memory reuse, without a game or graphics device.
// SPDX-License-Identifier: MIT
#include <cstdio>
#include <thread>
#include <vector>

#include "addon/lighting_profile.hpp"
#include "addon/pipeline_registry.hpp"
#include "addon/shadow_casters.hpp"
#include "capture/capture_allocation.hpp"
#include "capture/capture_history.hpp"
#include "capture/rebuild_order.hpp"

int main() {
  using namespace ff7rt::capture::storage;
  int failures = 0;
  auto check = [&](bool ok, const char* message) {
    if (!ok) {
      ++failures;
      std::fprintf(stderr, "FAIL: %s\n", message);
    }
  };

  {
    ff7rt::lighting::ProfileState profiles;
    const auto initial = profiles.Active();
    auto next = initial;
    next.mode = ff7rt::lighting::Mode::kRay;
    check(profiles.Request(initial, next) && profiles.Active() == initial, "edits wait for present");
    profiles.Toggle();
    check(!profiles.Request(initial, initial), "stale edits cannot overwrite newer settings");
    ff7rt::lighting::Profile published;
    const auto previous = profiles.Publish(published);
    check(previous == initial && profiles.Active() == published && published.mode == next.mode && !published.enabled,
          "present publishes the toggle with the pending mode");
  }

  using ff7rt::capture::SceneHistory;
  using Result = SceneHistory::Result;
  using ff7rt::capture::CharacterOrder;
  using ff7rt::capture::DrawBudget;
  using ff7rt::capture::DrawWork;
  using ff7rt::capture::RebuildOrder;
  check(CharacterOrder(true, 10, 3) < CharacterOrder(false, 100, 0) &&
            CharacterOrder(true, 100, 4) < CharacterOrder(true, 10, 3),
        "largest changed character first");
  check(CharacterOrder(true, 50, 0) < CharacterOrder(true, 50, 1) &&
            CharacterOrder(false, 1, 0) < CharacterOrder(false, 50, 1),
        "stable ties and maintenance");
  const DrawBudget initial{0, 2, 0, 100}, partial{1, 2, 80, 100}, full{2, 2, 90, 100};
  using ff7rt::capture::DrawKey;
  using ff7rt::capture::ShapeKind;
  ff7rt::capture::FirstBuild reservation;
  const DrawBudget after_early_list{1, 2, 10, 100};
  const DrawKey early{1, ShapeKind::kCharacter}, character{5, ShapeKind::kCharacter}, prop{5, ShapeKind::kSection},
      large{9, ShapeKind::kCharacter};
  for (auto owner : {character, prop, large, character}) {
    check(initial.Schedule(reservation, early, 10, false, true, false, true) == DrawWork::kBuild,
          "ordinary work has a turn between reservations");
    for (auto key : {large, prop, character}) {
      check(after_early_list.Schedule(reservation, key, key == large ? 101 : 95, false, true, false, key != prop) ==
                DrawWork::kWait,
            "later list waits for the first build");
    }
    reservation.Advance();
    check(reservation.Reserved(0) &&
              initial.Schedule(reservation, early, 10, false, true, false, true) == DrawWork::kWait,
          "earlier lists and environment leave the first build available");
    check(initial.Schedule(reservation, {2, ShapeKind::kSection}, 10, false, false, true, false) == DrawWork::kKeep,
          "reserved build defers prop maintenance");
    for (auto key : {large, prop, character})
      check(reservation.Reserved(0, key) == (key != owner), "rotate across shapes with independent identities");
    check(initial.Schedule(reservation, owner, owner == large ? 101 : 95, false, true, false, owner != prop) ==
                  DrawWork::kBuild &&
              !reservation.Reserved(1),
          "waiting shapes progress across lists");
    reservation.Advance();
  }
  check(full.Schedule(reservation, prop, 1, false, true, false, false) == DrawWork::kWait, "count limit blocks prop");
  reservation.Advance();
  check(reservation.Reserved(0) && !reservation.Reserved(0, prop), "count limit also reserves a turn");
  reservation.Advance();
  check(!reservation.Reserved(0), "missing shape loses its reservation after one frame");
  check(initial.Choose(101, false, true, false, true) == DrawWork::kBuild &&
            partial.Choose(21, false, true, false, true) == DrawWork::kWait,
        "only first new shape may exceed limit");
  check(partial.Choose(20, false, false, true, false) == DrawWork::kBuild &&
            full.Choose(1, false, true, false, false) == DrawWork::kWait,
        "exact triangle and count limits");
  check(full.Choose(1, false, false, true, true) == DrawWork::kRefit &&
            full.Choose(1, false, false, true, false) == DrawWork::kKeep,
        "defer optional maintenance");
  check(initial.Choose(1, true, true, true, true) == DrawWork::kRefit &&
            initial.Choose(1, true, true, true, false) == DrawWork::kKeep,
        "pending build keeps its ownership");
  ff7rt::capture::FrameBuildSchedule cut(1, 100);
  cut.RecordDraw(60);
  cut.NoteShot(2);
  check(cut.Plan(prop, 1, false, false, true, false) == DrawWork::kKeep &&
            cut.Plan(character, 1, false, false, true, true) == DrawWork::kRefit && !cut.CanBuildEnvironment(1),
        "only new shapes can use extra builds on a cut");
  check(cut.Plan(prop, 41, false, true, false, false) == DrawWork::kWait &&
            cut.Plan(prop, 39, false, true, false, false) == DrawWork::kBuild,
        "new shot keeps the triangle limit");
  cut.RecordDraw(39);
  check(cut.Plan(character, 1, false, true, false, true) == DrawWork::kWait, "count includes pre-cut work");
  cut.Advance();
  check(cut.Peak() == 2 && cut.Plan(prop, 1, false, true, false, false) == DrawWork::kWait &&
            cut.Plan(character, 1, false, true, false, true) == DrawWork::kBuild,
        "new shot keeps reservations and records the peak");
  cut.RecordDraw(1);
  check(cut.Plan(prop, 1, false, true, false, false) == DrawWork::kWait, "ordinary limit on the next present");
  // Exercise the same frame owner as the renderer, including environment work.
  ff7rt::capture::FrameBuildSchedule schedule(2, 100);
  schedule.NoteLighting();
  schedule.RecordDraw(10);
  check(schedule.Plan(prop, 95, false, true, false, false) == DrawWork::kWait && !schedule.CanBuildEnvironment(101),
        "late prop and environment both request a turn");
  schedule.Advance();
  check(schedule.Peak() == 1 && !schedule.CheckEnvironment(true), "draw reservation carries environment request");
  check(schedule.Plan(prop, 95, false, true, false, false) == DrawWork::kBuild, "prop wins next frame");
  schedule.RecordDraw(95);
  schedule.NoteLighting();
  schedule.Advance();
  check(schedule.CheckEnvironment(true) && schedule.CanBuildEnvironment(101), "environment turn survives deferral");
  schedule.RecordEnvironment(101);
  check(schedule.Plan(character, 1, false, true, false, true) == DrawWork::kWait, "environment shares draw limits");
  schedule.Advance();
  schedule.ResetPeak();
  check(schedule.Peak() == 0 && !schedule.CheckEnvironment(false), "diagnostics cannot clear a reservation");
  schedule = ff7rt::capture::FrameBuildSchedule(2, 100);
  check(schedule.CheckEnvironment(true) && schedule.CanBuildEnvironment(100), "new device inherits no reservations");
  schedule.NoteLighting();
  schedule.Advance();
  check(!schedule.CheckEnvironment(true), "leave first build for next lighting batch");
  schedule.Advance();
  check(schedule.CheckEnvironment(true), "missed light costs only one frame");
  for (int frame = 0; frame < 100; ++frame) {
    schedule.NoteLighting();
    check(schedule.CheckEnvironment(true) && schedule.CanBuildEnvironment(10),
          "lighting releases the remaining budget");
    schedule.Advance();
    check(!schedule.CheckEnvironment(true), "next light keeps the first turn");
  }
  schedule.NoteLighting();
  schedule.RecordDraw(100);
  check(schedule.CheckEnvironment(true) && !schedule.CanBuildEnvironment(10), "oversubscribed prefab requests a turn");
  schedule.Advance();
  check(schedule.CheckEnvironment(true), "continuous lighting honors prefab reservation");
  check(!SceneHistory::InEndingShot(0, 0) && !SceneHistory::InEndingShot(8, 10) && SceneHistory::InEndingShot(9, 10) &&
            SceneHistory::InEndingShot(11, 10),
        "camera cut survey boundary");
  check(RebuildOrder(true, false, 0, 100) < RebuildOrder(false, true, 0, 0), "visible first");
  check(RebuildOrder(true, false, UINT64_MAX, 0) < RebuildOrder(true, false, 0, 1), "changed before coarsening");
  check(RebuildOrder(true, true, 0, 0) < RebuildOrder(true, false, 1, 0) &&
            RebuildOrder(true, false, 0, 8) < RebuildOrder(true, false, 0, 9),
        "retry and oldest first");
  SceneHistory history;
  check(!history.Find(0), "zero is not a scene");
  const auto serial = history.Begin(10);
  auto* layout = history.Find(serial);
  layout->groups_at = {{0, 7}, {3, 8}, {3, 9}};
  uint32_t first = 0;
  check(layout->GroupAt(5, &first) == 9 && first == 3 && !layout->GroupAt(10, &first),
        "empty groups and instance limit");
  for (uint32_t i = 0; i < SceneHistory::kLayouts; ++i) history.Begin(2);
  check(!history.Find(serial) && history.Find(serial + SceneHistory::kLayouts)->groups_at.empty(),
        "late read cannot update a reused layout");
  history.Survey(96);
  history.Survey(107);
  check(history.FittingSurvey(100) == 96 && !history.FittingSurvey(172), "delayed readback window");
  check(history.Observe(1, 1, 100) == Result::Drop && history.Observe(1, 0, 102) == Result::Duplicate,
        "duplicate read cannot change the verdict");
  check(!history.FittingSurvey(107), "ignore surveys near a mismatch");
  history.Watch(101);
  history.Watch(121);
  check(history.CanCheckAbsence(125) && !history.Watching(186), "watch extends without restarting");
  uint64_t since = 0;
  check(history.Cut(150, since) && !since, "unfit shot");
  history = {};
  check(!history.Cut(1, since) && !since && !history.Surveyed(96) && !history.Watching(1),
        "device reset clears cut, verdict, surveys and watch");

  ff7rt::addon::ShadowCasters casters;
  check(casters.Casts(123), "before shadow draws all sections cast");
  casters.Record(0);
  check(casters.Casts(0) && !casters.Casts(1), "zero and one are distinct keys");
  std::vector<std::thread> writers;
  // Force the same 64 probes for all 128 keys and insert duplicates from competing workers.
  for (int i = 0; i < 4; ++i) {
    writers.emplace_back([&] {
      for (unsigned j = 0; j < 128; ++j) casters.Record(1 + j * 16384);
    });
  }
  for (auto& t : writers) t.join();
  check(casters.Count() == 129, "concurrent registration is idempotent");
  for (unsigned j = 0; j < 128; ++j) check(casters.Casts(1 + j * 16384), "overflow lookup");
  check(!casters.Casts(1 + 128 * 16384), "overflow miss");
  casters.Reset();
  check(casters.Count() == 0 && casters.Casts(123), "new device starts permissive");
  casters.Record(42);
  check(!casters.Casts(0) && !casters.Casts(1) && !casters.Casts(1 + 127 * 16384), "no stale cache entries");

  struct Info {
    uint32_t water_pending, first, second;
  };
  using Registry = ff7rt::addon::PipelineRegistry<Info>;
  Registry pipelines;
  Registry::Cache cache;
  check(!pipelines.Lookup(cache, 10).known, "unknown pipeline");
  pipelines.Publish(10, {1, 0, 0});
  check(!pipelines.Current(cache) && pipelines.Lookup(cache, 10).known, "publication invalidates a cached miss");
  Info removed{};
  check(pipelines.Take(10, removed) && removed.water_pending == 1, "take original at destruction");
  pipelines.Publish(10, {2, 0, 0});
  check(!pipelines.Current(cache), "same handle needs another lookup");
  check(!pipelines.FinishWater(10, {1, 5, 6}) && pipelines.Pending(10, 2), "late result rejected after reuse");
  check(pipelines.Lookup(cache, 10).info.water_pending == 2, "new ticket visible");
  check(pipelines.FinishWater(10, {2, 7, 8}) && !pipelines.Current(cache), "completion invalidates pending bind");
  const auto& result = pipelines.Lookup(cache, 10).info;
  check(!result.water_pending && result.first == 7 && result.second == 8, "both clones published");
  check(!pipelines.FinishWater(10, {2, 9, 10}), "duplicate completion rejected");
  check(pipelines.Take(10, removed) && !pipelines.Lookup(cache, 10).known, "destruction invalidates lookup");
  pipelines.Publish(11, {3, 0, 0});
  check(pipelines.FinishWater(11, {3, 0, 0}) && !pipelines.Pending(11, 3), "failed compile clears pending flag");

  Allocator pool;
  StatusWords words;
  pool.Reset(256, 1024);
  words.Reset(1);
  pool.Tick({10, {}});
  words.Tick({10, {}});
  Range a{}, b{}, c{};
  uint32_t offset = kNoWord;
  check(!pool.Allocate(UINT32_MAX, &a), "alignment overflow");
  check(pool.Allocate(257, &a) && a.bytes == 512 && a.offset == 256, "aligned first fit");
  check(pool.Allocate(1, &b) && pool.Allocate(256, &c), "exact capacity");
  check(words.Take(&offset) && offset == 0, "one status word");
  pool.Free(a, 12);
  words.Give(offset, 12);
  for (const Retirement& pending : std::vector<Retirement>{{11, {}}, {43, {}}, {44, {9, 10}}, {45, {12}}}) {
    pool.Tick(pending);
    words.Tick(pending);
    check(!pool.Allocate(1, &a) && !words.Take(&offset), "early or overlapping pending list prevents reuse");
  }
  const Retirement safe{46, {9, 13}};
  pool.Tick(safe);
  words.Tick(safe);
  check(words.Take(&offset) && offset == 0 && !words.Take(&offset), "one recycled word");
  pool.FreeNow(c);
  check(pool.AllocateSlots(3, &a) && a.bytes == 512, "fragmented pool gives largest free span");
  pool.FreeNow(a);
  pool.FreeNow(b);
  check(pool.longest_free() == 1024 && !pool.in_use(), "coalesced adjacent ranges");
  if (!failures) std::puts("capture_state_test: all passed");
  return failures ? 1 : 0;
}
