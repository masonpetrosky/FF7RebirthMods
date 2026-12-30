// The CPU-side state of draw capture and GPU memory reuse, without a game or graphics device.
// SPDX-License-Identifier: MIT
#include <cstdio>
#include <thread>
#include <vector>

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

  using ff7rt::capture::SceneHistory;
  using Result = SceneHistory::Result;
  using ff7rt::capture::RebuildOrder;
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
