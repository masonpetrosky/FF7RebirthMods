// Offline check of build 50 (docs/plan.md, "Build 50"): a group out of view stays in our scene. Session 82's instant
// shifts at The Hold's doors: the game gives its global slots to the groups in view, and a group whose slot showed
// another and that was unseen for kReplacedFrames was dropped, so turning back to the doors found the outdoor groups
// gone from our scene for their first build's frames. On the bar's capture 8760 (its six chains, tools/keep_f8760.sh),
// chain 2438's one group (2a35aa6f1c29b8e1, one of those session 82's log saw dropped and built again) is taken out of
// view: its chain left out of the frames (no pass finds it) while chain 2200's meshlet pass is given its global slot.
//   A  Build 50: 300 frames on, the group still in use with the same generation and BLASes, counted kept; back in
//      view (its chain in the frames, 2200 in its own slot), nothing new, cut or built, and none kept.
//   B  Build 49's rule (keep_unseen_frames 0): the group dropped once unseen kReplacedFrames; back in view, built
//      again from scratch: the frames that takes are session 82's frames without our light.
//   C  Memory short (keep_free_percent 100): chain 2075 out of view first (its groups' slots given to chain 2298's
//      meshlet pass), 2438 later: the kept groups go one a present, the longest unseen first (2075's before 2438's),
//      every group in view in use throughout.
//   D  keep_unseen_frames 400: kept 300 frames unseen, dropped at 400 (to the frame of its last sighting, by 450),
//      counted as unseen too long.
// keep_test <survey reference> <depth folder> <View cbuffer> <draws reference> --more-chains <c2075,c2200,c2298,
//           c2438,...> [--gbv]
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "kalm_scene.hpp"

namespace {

using ff7rt::PassKind;
using ff7rt::test::FakeGame;

constexpr uint32_t kSlotWord = 420;  // the meshlet pass's BatchableCountsParameters.y: its first group's global slot
// A group's last sighting is the frame whose survey last found it, which may be a frame or so before the test takes it
// out of view (under GPU-based validation: D's drop came 399 frames after it): frames counted from then are this many
// fewer at most.
constexpr int kSightingSlack = 4;

std::vector<std::string> SplitComma(const std::string& s) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= s.size()) {
    const size_t comma = s.find(',', start);
    const size_t end = comma == std::string::npos ? s.size() : comma;
    if (end > start) out.push_back(s.substr(start, end - start));
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return out;
}

// The groups a chain's culling pass finds (its own groups).
std::vector<uint64_t> GroupsOf(const FakeGame& game) {
  std::vector<uint64_t> out;
  for (const auto& [e, x] : game.expected[static_cast<int>(PassKind::kCulling)].elements) out.push_back(x.fingerprint);
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 5) {
    std::printf("usage: keep_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
                "--more-chains <c2075,c2200,c2298,c2438,...> [--gbv]\n");
    return 2;
  }
  bool gbv = false;
  std::vector<std::string> more_chains;
  for (int i = 5; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--gbv") gbv = true;
    else if (arg == "--more-chains" && i + 1 < argc) more_chains = SplitComma(argv[++i]);
  }
  // The chains by name: the one taken out of view, the one given its slot, and C's pair.
  const auto chain = [&](const char* name) {
    for (size_t i = 0; i < more_chains.size(); ++i)
      if (more_chains[i].find(name) != std::string::npos) return static_cast<int>(i);
    return -1;
  };
  const int i2438 = chain("c2438"), i2200 = chain("c2200"), i2075 = chain("c2075"), i2298 = chain("c2298");
  if (i2438 < 0 || i2200 < 0 || i2075 < 0 || i2298 < 0) {
    std::printf("--more-chains needs the bar's chains 2075, 2200, 2298 and 2438\n");
    return 2;
  }
  ff7rt::test::KalmScene scene;
  scene.more_surveys = more_chains;
  std::string error;
  if (!scene.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Checks& check = scene.check;
  ff7rt::capture::Manager& manager = scene.manager;
  auto& frames = scene.frames();
  FakeGame& g2438 = *scene.more_games[i2438];
  FakeGame& g2200 = *scene.more_games[i2200];
  FakeGame& g2075 = *scene.more_games[i2075];
  FakeGame& g2298 = *scene.more_games[i2298];
  const uint32_t slot2438 = g2438.GlobalsWord(PassKind::kMeshlet, kSlotWord);
  const uint32_t slot2200 = g2200.GlobalsWord(PassKind::kMeshlet, kSlotWord);
  const uint32_t slot2075 = g2075.GlobalsWord(PassKind::kMeshlet, kSlotWord);
  const uint32_t slot2298 = g2298.GlobalsWord(PassKind::kMeshlet, kSlotWord);
  const std::vector<uint64_t> out2438 = GroupsOf(g2438);
  std::vector<uint64_t> out2075;
  for (const uint64_t fp : GroupsOf(g2075))
    if (manager.Ready(fp)) out2075.push_back(fp);
  // Every group in use now, and those that stay in view throughout (all but the chains taken out).
  std::vector<uint64_t> in_view;
  for (const auto& g : scene.more_games)
    for (const uint64_t fp : GroupsOf(*g))
      if (manager.Ready(fp) && std::find(out2438.begin(), out2438.end(), fp) == out2438.end() &&
          std::find(out2075.begin(), out2075.end(), fp) == out2075.end())
        in_view.push_back(fp);
  for (const uint64_t fp : GroupsOf(scene.game))
    if (manager.Ready(fp)) in_view.push_back(fp);
  std::printf("the bar's scene: %zu groups, chain 2438's %zu (slot %u), 2200's slot %u, 2075's %zu in use (slot %u), "
              "2298's slot %u; %zu groups in view throughout\n",
              manager.group_count(), out2438.size(), slot2438, slot2200, out2075.size(), slot2075, slot2298,
              in_view.size());
  check(out2438.size() == 1 && manager.Ready(out2438[0]), "chain 2438's group is not in use after the scene opened");
  check(!out2075.empty(), "none of chain 2075's groups is in use");
  if (check.wrong != 0) return 1;
  const uint64_t fp = out2438[0];

  const auto hide = [&](FakeGame& game, FakeGame& thief, uint32_t slot) {
    auto& more = frames.more_games;
    more.erase(std::remove(more.begin(), more.end(), &game), more.end());
    check(thief.SetGlobalsWord(scene.gpu, PassKind::kMeshlet, kSlotWord, slot), "a meshlet pass's slot not set");
  };
  const auto show = [&](FakeGame& game, FakeGame& thief, uint32_t own_slot) {
    frames.more_games.push_back(&game);
    check(thief.SetGlobalsWord(scene.gpu, PassKind::kMeshlet, kSlotWord, own_slot), "a meshlet pass's slot not reset");
  };
  const auto all_in_view = [&]() {
    for (const uint64_t g : in_view)
      if (!manager.Ready(g)) return false;
    return true;
  };
  for (int i = 0; i < 30; ++i) frames.Run();

  // A: build 50's rule (the add-on's defaults).
  {
    ff7rt::capture::Manager::GroupView before;
    manager.GroupOf(fp, &before);
    hide(g2438, g2200, slot2438);
    bool ready = true, view = true;
    for (int i = 0; i < 300; ++i) {
      frames.Run();
      ready = ready && manager.Ready(fp);
      view = view && all_in_view();
    }
    ff7rt::capture::Manager::GroupView after;
    manager.GroupOf(fp, &after);
    const uint32_t kept = manager.kept_groups();
    const auto s0 = manager.stats();
    show(g2438, g2200, slot2200);
    bool back = true;
    for (int i = 0; i < 30; ++i) {
      frames.Run();
      back = back && manager.Ready(fp);
    }
    const auto s1 = manager.stats();
    std::printf("A, build 50: out of view 300 frames, in use throughout: %s, the same generation and BLASes: %s, kept "
                "%u; back in view: in use throughout %s, new groups %llu, first builds %llu, cuts %llu, BLAS builds "
                "%llu; kept now %u\n",
                ready ? "yes" : "NO", after.serial == before.serial && after.blas == before.blas ? "yes" : "NO", kept,
                back ? "yes" : "NO", static_cast<unsigned long long>(s1.groups_new - s0.groups_new),
                static_cast<unsigned long long>(s1.first_builds - s0.first_builds),
                static_cast<unsigned long long>(s1.cuts_recorded - s0.cuts_recorded),
                static_cast<unsigned long long>(s1.blas_built - s0.blas_built), manager.kept_groups());
    check(ready && back, "A: chain 2438's group not in use throughout");
    check(after.serial == before.serial && after.blas == before.blas, "A: its generation or BLASes changed");
    check(kept == 1, "A: not counted kept out of its slot (was its slot given to chain 2200's group?)");
    check(s1.groups_new == s0.groups_new && s1.first_builds == s0.first_builds &&
              s1.cuts_recorded == s0.cuts_recorded && s1.blas_built == s0.blas_built,
          "A: back in view, something was made, cut or built");
    check(manager.kept_groups() == 0, "A: still counted kept once back in view");
    check(view, "A: a group in view was not in use");
  }

  // B: build 49's rule.
  {
    manager.SetKeep(0, 12);
    const auto s0 = manager.stats();
    hide(g2438, g2200, slot2438);
    int gone = -1;
    for (int i = 0; i < 400 && gone < 0; ++i) {
      frames.Run();
      if (!manager.Ready(fp)) gone = i + 1;
    }
    const auto s1 = manager.stats();
    for (int i = 0; i < 10; ++i) frames.Run();
    show(g2438, g2200, slot2200);
    int back = 0;  // frames back in view until in use again
    while (!manager.Ready(fp) && back < 600) {
      frames.Run();
      ++back;
    }
    const auto s2 = manager.stats();
    std::printf("B, build 49's rule: dropped %d frames after it went out of view (dropped %llu, for age %llu); back in "
                "view, in use again after %d frames (session 82: 15-36 frames without our light at a time; new "
                "groups %llu, first builds %llu)\n",
                gone, static_cast<unsigned long long>(s1.groups_dropped - s0.groups_dropped),
                static_cast<unsigned long long>(s1.kept_dropped_age - s0.kept_dropped_age), back,
                static_cast<unsigned long long>(s2.groups_new - s1.groups_new),
                static_cast<unsigned long long>(s2.first_builds - s1.first_builds));
    check(gone >= 120 - kSightingSlack && s1.groups_dropped - s0.groups_dropped == 1 &&
              s1.kept_dropped_age == s0.kept_dropped_age,
          "B: build 49's rule did not drop the group once (at kReplacedFrames, not for age)");
    check(manager.Ready(fp) && s2.groups_new - s1.groups_new == 1,
          "B: back in view the group was not built again as new");
    manager.SetKeep(18000, 12);
  }

  // C: memory short: the kept groups go one a present, the longest unseen first.
  {
    hide(g2075, g2298, slot2075);
    for (int i = 0; i < 50; ++i) frames.Run();
    hide(g2438, g2200, slot2438);
    for (int i = 0; i < 200; ++i) frames.Run();
    const uint32_t kept = manager.kept_groups();
    bool kept_ready = manager.Ready(fp);
    for (const uint64_t g : out2075) kept_ready = kept_ready && manager.Ready(g);
    const auto s0 = manager.stats();
    manager.SetKeep(18000, 100);
    std::vector<uint64_t> order;
    std::vector<uint64_t> candidates = out2075;
    candidates.push_back(fp);
    bool one_a_present = true, view = true;
    for (int i = 0; i < 40 && order.size() < candidates.size(); ++i) {
      frames.Run();
      size_t gone_now = 0;
      for (const uint64_t g : candidates)
        if (!manager.Ready(g) && std::find(order.begin(), order.end(), g) == order.end()) {
          order.push_back(g);
          ++gone_now;
        }
      one_a_present = one_a_present && gone_now <= 1;
      view = view && all_in_view();
    }
    const auto s1 = manager.stats();
    const bool longest_first = order.size() == candidates.size() && order.back() == fp;
    std::printf("C, memory short: kept %u (in use: %s), then dropped %zu of %zu for room (counted %llu), one a "
                "present: %s, chain 2438's last (the latest out of view): %s, every group in view in use: %s\n",
                kept, kept_ready ? "yes" : "NO", order.size(), candidates.size(),
                static_cast<unsigned long long>(s1.kept_dropped_room - s0.kept_dropped_room),
                one_a_present ? "yes" : "NO", longest_first ? "yes" : "NO", view ? "yes" : "NO");
    check(kept == candidates.size() && kept_ready,
          "C: the groups out of view were not all kept before memory ran short");
    check(order.size() == candidates.size() && s1.kept_dropped_room - s0.kept_dropped_room == candidates.size(),
          "C: not every kept group was dropped for room");
    check(one_a_present, "C: more than one kept group dropped at a present");
    check(longest_first, "C: chain 2438's group (the latest out of view) was not the last dropped");
    check(view, "C: a group in view was dropped");
    manager.SetKeep(18000, 12);
    show(g2075, g2298, slot2298);
    show(g2438, g2200, slot2200);
    std::vector<uint64_t> all = candidates;
    frames.RunUntil(
        [&]() {
          for (const uint64_t g : all)
            if (!manager.Ready(g)) return false;
          return true;
        },
        900, "the dropped groups built again");
  }

  // D: kept until unseen keep_unseen_frames.
  {
    manager.SetKeep(400, 12);
    const auto s0 = manager.stats();
    hide(g2438, g2200, slot2438);
    for (int i = 0; i < 300; ++i) frames.Run();
    const bool kept_300 = manager.Ready(fp);
    int gone = 300;
    while (manager.Ready(fp) && gone < 700) {
      frames.Run();
      ++gone;
    }
    const auto s1 = manager.stats();
    std::printf("D, keep_unseen_frames 400: in use 300 frames out of view: %s; dropped %d frames out (for age %llu)\n",
                kept_300 ? "yes" : "NO", gone,
                static_cast<unsigned long long>(s1.kept_dropped_age - s0.kept_dropped_age));
    check(kept_300, "D: dropped before keep_unseen_frames");
    check(gone >= 400 - kSightingSlack && gone <= 450 && s1.kept_dropped_age - s0.kept_dropped_age == 1,
          "D: not dropped for age at keep_unseen_frames");
    manager.SetKeep(18000, 12);
    show(g2438, g2200, slot2200);
    frames.RunUntil([&]() { return manager.Ready(fp); }, 600, "chain 2438's group built again");
  }

  manager.Shutdown();
  const UINT64 errors = scene.gpu.DebugErrors();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
