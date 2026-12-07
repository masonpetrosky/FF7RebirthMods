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
//   E  Build 61 (docs/plan.md, "A group the game shows only where ours do not fit leaves our scene once it stops
//      drawing it"; session 93's pause menu stage): the scene's fit judged every frame against the capture's depth or
//      the same 5% farther, the groups only chain 2075's base pass draws (the grid's rays meet them; never chain
//      2438's) as the stage. E1 (the menu), every chain drawn with the depth 5% farther: not fit, 2075's groups never
//      marked drawn where ours fit, none leaves. E2 (the world), 2075 out of the frames with the capture's depth: fits,
//      every other group marked so, 2075's not. E3 (the menu again), 2075 drawn with the depth 5% farther: its groups
//      back with nothing built, unmarked, and they stay. E4 (the menu closed), 2075 out of the frames: its groups a
//      naming counts against since (a frame surveyed without them) out of our scene kAbsentFrames after their last
//      drawing or at that naming, the often named within 40 frames, no other, the scene's environment instances
//      fewer. E5, 2075 back: its groups back by the base pass's next survey with nothing built. E6, the menu's guard:
//      the same groups marked (drawn with the capture's depth), then out of the frames with the depth 5% farther, stay.
// keep_test <survey reference> <depth folder> <View cbuffer> <draws reference> --more-chains <c2075,c2200,c2298,
//           c2438,...> [--gbv]
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "kalm_scene.hpp"
#include "scene_fit.hpp"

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

// The groups a chain's base pass draws (of 8760's chains only 1950's, 2075's and 2438's have one: they draw the
// others' groups too).
std::vector<uint64_t> DrawnBy(const FakeGame& game) {
  std::vector<uint64_t> out;
  for (const auto& [e, x] : game.expected[static_cast<int>(PassKind::kBase)].elements) out.push_back(x.fingerprint);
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

  // E: build 61. The scene's fit judged at every frame's sun draw (scene_fit.hpp) against the capture's depth or the
  // same 5% farther (reverse Z: its device depth / 1.05, so that our rays meet everything nearer than it), the newest
  // judgement done given to the manager after each frame (NoteFit), as the add-on gives it at its present.
  {
    std::string fit_error;
    check(ff7rt::scene_fit::Initialize(scene.gpu.device, &fit_error), "E: no fit judge: " + fit_error);
    const size_t pixels = size_t{scene.width} * scene.height;
    const std::vector<uint8_t> raw = ff7rt::test::ReadFile(ff7rt::test::SceneDepthStem(argv[2]).string() + ".bin");
    std::vector<uint8_t> bytes[2] = {std::vector<uint8_t>(pixels * 4), std::vector<uint8_t>(pixels * 4)};
    if (raw.size() >= pixels * 8)
      for (size_t p = 0; p < pixels; ++p) {
        float z;
        memcpy(&z, raw.data() + p * 8, 4);  // D32S8: the depth, the stencil, padding
        memcpy(bytes[0].data() + p * 4, &z, 4);
        z /= 1.05f;
        memcpy(bytes[1].data() + p * 4, &z, 4);
      }
    ID3D12Resource* depths[2] = {};
    for (int i = 0; i < 2; ++i)
      depths[i] = ff7rt::test::PixelTexture(scene.gpu, bytes[i], scene.width, scene.height, DXGI_FORMAT_R32_FLOAT);
    check(depths[0] != nullptr && depths[1] != nullptr, "E: the capture's depth not read");
    if (check.wrong != 0) return 1;
    ID3D12DescriptorHeap* fit_heap = nullptr;
    const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    scene.gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&fit_heap));
    const UINT increment = scene.gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (int i = 0; i < 2; ++i) {
      D3D12_CPU_DESCRIPTOR_HANDLE h = fit_heap->GetCPUDescriptorHandleForHeapStart();
      h.ptr += SIZE_T{static_cast<UINT>(i)} * increment;
      scene.gpu.device->CreateShaderResourceView(depths[i], nullptr, h);
    }
    bool farther = true;     // the depth judged: the capture's 5% farther, or its own
    uint32_t environment = 0;  // the last frame's scene's environment instances
    ff7rt::scene_fit::Counts counts;  // a judgement of the last few
    frames.sun_scene = true;
    frames.at_sun_draw = [&](ID3D12GraphicsCommandList* list, const ff7rt::capture::Manager::SceneView& s) {
      list->SetDescriptorHeaps(1, &fit_heap);
      ff7rt::scene_fit::Inputs in;
      in.depth = fit_heap->GetGPUDescriptorHandleForHeapStart();
      in.depth.ptr += farther ? increment : 0;
      in.view = frames.view->GetGPUVirtualAddress();
      in.tlas = s.tlas;
      in.records = s.records;
      in.uv_soup = s.uv_soup;
      in.masks = s.masks;
      memcpy(in.alpha_limits, s.alpha_limits, sizeof(in.alpha_limits));
      in.environment_instances = s.environment_instances;
      in.scene_serial = s.serial;
      in.frame = s.frame;
      ff7rt::scene_fit::Record(list, in);
      list->SetDescriptorHeaps(1, &scene.game.heap);
      environment = s.environment_instances;
    };
    frames.after_frame = [&]() {
      ff7rt::scene_fit::Named named;
      if (ff7rt::scene_fit::ReadNamed(&named))
        manager.NoteFit({named.record, named.verdict, named.serial, named.frame, named.names, ff7rt::scene_fit::kGridY});
      ff7rt::scene_fit::Read(&counts);
    };
    const auto view_of = [&](uint64_t g) {
      ff7rt::capture::Manager::GroupView v;
      manager.GroupOf(g, &v);
      return v;
    };
    const auto drop = [&](FakeGame& game) {  // a chain out of the frames, its slot its own
      frames.more_games.erase(std::remove(frames.more_games.begin(), frames.more_games.end(), &game),
                              frames.more_games.end());
    };
    // The groups in our scene only chain 2075's base pass draws (its own and chain 2298's and 2200's, which have
    // none: of the bar's chains with a base pass, 2075's groups are the ones the judgement's grid meets, no ray of it
    // chain 2438's group) take the menu stage's part; every other group in our scene stays drawn.
    const auto in = [](const std::vector<uint64_t>& v, uint64_t o) { return std::find(v.begin(), v.end(), o) != v.end(); };
    std::vector<uint64_t> leaving, others;
    for (const uint64_t o : DrawnBy(g2075))
      if (manager.Ready(o) && !in(DrawnBy(scene.game), o) && !in(DrawnBy(g2438), o) && !in(leaving, o))
        leaving.push_back(o);
    for (const FakeGame* g : [&]() {
           std::vector<const FakeGame*> all = {&scene.game};
           for (const auto& m : scene.more_games) all.push_back(m.get());
           return all;
         }())
      for (const uint64_t o : GroupsOf(*g))
        if (manager.Ready(o) && !in(leaving, o) && !in(others, o)) others.push_back(o);
    const auto marked = [&](const std::vector<uint64_t>& v) {
      size_t n = 0;
      for (const uint64_t o : v) n += view_of(o).fit_drawn;
      return n;
    };
    const auto out_of_scene = [&](const std::vector<uint64_t>& v) {
      size_t n = 0;
      for (const uint64_t o : v) n += view_of(o).absent;
      return n;
    };
    // Of those, the ones the judgement's grid meets (named in E1: a group no ray of it meets is never named, and stays),
    // and the ones it meets most (named in more than half E1's judgements, as the menu's stage, which fills the view).
    std::vector<uint64_t> met, often;
    // The environment instances of the last frame's scene with every one of them (a frame's scene is recorded before
    // the judgements read at its end). While timing (from a frame on): per group met, the frames of its first naming
    // of a judgement from that frame on and of its first such naming that counts (GroupView::named_ago), the frame it
    // left.
    uint32_t with = 0;
    int timing_from = -1;
    std::map<uint64_t, uint64_t> named_before;
    std::map<uint64_t, int> named_first, counted_first, out_at;
    const auto run = [&]() {
      const bool all_in = out_of_scene(leaving) == 0;
      frames.Run();
      if (all_in) with = environment;
      for (const uint64_t o : timing_from >= 0 ? met : std::vector<uint64_t>()) {
        const auto v = view_of(o);
        if (frames.frame < timing_from + 8)  // judged up to the last frame drawn (read 7 frames on)
          named_before[o] = v.named;
        else if (named_first.count(o) == 0 && v.named > named_before[o])
          named_first[o] = frames.frame;
        if (counted_first.count(o) == 0 && v.named_ago < static_cast<uint64_t>(frames.frame - timing_from))
          counted_first[o] = frames.frame;  // a naming that counts, of a frame after timing began
        if (out_at.count(o) == 0 && v.absent) out_at[o] = frames.frame;
      }
    };
    const auto counted = [&](const char* what) {
      std::printf("%s: judged %s, %u of %u points within 1%%, ours nearer at %u; ", what,
                  counts.verdict == 0 ? "to fit" : "not to fit", counts.within, counts.points, counts.nearer);
    };
    const auto named = [&](const std::vector<uint64_t>& v) {
      std::string s;
      for (const uint64_t o : v) s += (s.empty() ? "" : " ") + std::to_string(view_of(o).named);
      return s;
    };
    const auto built = [&](const ff7rt::capture::Manager::Stats& a, const ff7rt::capture::Manager::Stats& b) {
      return std::to_string(b.groups_new - a.groups_new) + " new groups, " + std::to_string(b.first_builds - a.first_builds) +
             " first builds, " + std::to_string(b.blas_built - a.blas_built) + " BLAS builds";
    };

    // E1 (the menu: its stage drawn where ours does not fit): every chain drawn, the depth 5% farther. Not fit, chain
    // 2075's groups never marked drawn where ours fit, none leaves.
    for (int i = 0; i < 100; ++i) run();
    const uint32_t with_all = with;
    counted("E1, every chain drawn, the depth 5% farther");
    std::printf("the %zu groups only chain 2075's base pass draws (of %zu in our scene) marked drawn where ours fit: "
                "%zu; groups out of our scene %u; judgements read %llu, instances named %llu\n",
                leaving.size(), leaving.size() + others.size(), marked(leaving), manager.absent_groups(),
                static_cast<unsigned long long>(manager.stats().fit_read),
                static_cast<unsigned long long>(manager.stats().fit_names));
    std::printf("  named per chain, its groups in our scene:");
    for (size_t c = 0; c <= scene.more_games.size(); ++c) {
      const FakeGame& g = c == 0 ? scene.game : *scene.more_games[c - 1];
      std::vector<uint64_t> ready;
      for (const uint64_t o : GroupsOf(g))
        if (manager.Ready(o)) ready.push_back(o);
      std::printf(" %s %s;", c == 0 ? "main" : more_chains[c - 1].substr(more_chains[c - 1].rfind('_') + 1).c_str(),
                  named(ready).c_str());
    }
    std::printf("\n");
    for (const uint64_t o : leaving) {
      if (view_of(o).named != 0) met.push_back(o);
      if (view_of(o).named * 2 > manager.stats().fit_read) often.push_back(o);
    }
    std::printf("  of the %zu groups only chain 2075's base pass draws, the judgement's grid meets %zu, %zu of them in "
                "more than half the judgements\n",
                leaving.size(), met.size(), often.size());
    check(counts.verdict != 0, "E1: the depth 5% farther judged to fit our scene");
    check(met.size() >= 3 && !often.empty(), "E1: chain 2075's groups not named nearer than the depth 5% farther");
    check(marked(leaving) == 0, "E1: a group of chain 2075's marked drawn where ours fit");
    check(manager.absent_groups() == 0, "E1: a group the game draws left our scene");

    // E2 (the world, where ours fits): chain 2075 out of the frames (its slots its own), the capture's depth. Fits, and
    // every other group is marked drawn where ours fit; 2075's are not. (The capture's depth holds them where ours
    // are, as no frame without them would: those named in its points that do not fit leave already.)
    drop(g2075);
    farther = false;
    int marked_in = 0;
    while (marked_in < 400 && (marked(others) != others.size() || counts.verdict != 0)) {
      run();
      ++marked_in;
    }
    for (int i = 0; i < 30; ++i) run();
    counted("E2, chain 2075 out of the frames, the capture's depth");
    std::printf("the other %zu groups marked drawn where ours fit in %d frames (%zu not); chain 2075's marked %zu, out "
                "of our scene %zu\n",
                others.size(), marked_in, others.size() - marked(others), marked(leaving), out_of_scene(leaving));
    check(counts.verdict == 0, "E2: the capture's depth not judged to fit our scene");
    check(marked(others) == others.size(), "E2: a group the game draws where ours fit not marked so");
    check(marked(leaving) == 0, "E2: a group of chain 2075's (out of the frames) marked drawn where ours fit");
    check(manager.absent_groups() == out_of_scene(leaving), "E2: a group the game draws left our scene");
    // Build 63: a camera cut after frames that fit takes nothing out.
    const uint32_t absent2 = manager.absent_groups();
    const uint32_t cut2 = manager.NoteCut();
    std::printf("  a camera cut after them: %u groups out at it, groups out %u (before it %u)\n", cut2,
                manager.absent_groups(), absent2);
    check(cut2 == 0 && manager.absent_groups() == absent2, "E2: a camera cut after frames that fit took a group out");

    // E3 (the menu opened again): chain 2075 back in the frames, the depth 5% farther. Its groups back in our scene by
    // the base pass's next survey with nothing built, still not marked, and they stay (drawn, though our rays meet them
    // nearer than the depth).
    const size_t out3 = out_of_scene(leaving);
    frames.more_games.push_back(&g2075);
    farther = true;
    const auto s3 = manager.stats();
    int back3 = 0;
    while (out_of_scene(leaving) != 0 && back3 < 200) {
      run();
      ++back3;
    }
    for (int i = 0; i < 60; ++i) run();
    const auto s3b = manager.stats();
    std::printf("E3, chain 2075 back in the frames, the depth 5%% farther: its groups back in our scene after %d frames "
                "(back %llu of %zu), out again 60 frames on %zu, marked %zu; the scene's environment instances %u (with "
                "them in E1: %u); %s\n",
                back3, static_cast<unsigned long long>(s3b.groups_back - s3.groups_back), out3, out_of_scene(leaving),
                marked(leaving), environment, with_all, built(s3, s3b).c_str());
    check(back3 <= 60 + kSightingSlack + 4 && s3b.groups_back - s3.groups_back == out3,
          "E3: chain 2075's groups not back by the base pass's next survey");
    check(out_of_scene(leaving) == 0 && manager.absent_groups() == 0, "E3: a group the game draws out of our scene");
    check(marked(leaving) == 0, "E3: a group of chain 2075's marked drawn where ours fit");
    check(environment == with_all, "E3: the scene's environment instances not as in E1");
    check(s3b.groups_new == s3.groups_new && s3b.first_builds == s3.first_builds && s3b.blas_built == s3.blas_built,
          "E3: something built again");

    // E4 (the menu closed): chain 2075 out of the frames again, the depth 5% farther. Each group met that a naming
    // counts against since (of a frame the base pass's surveys were read for and did not find it in) out of our scene
    // kAbsentFrames (24) after the base pass last found it (its last frame drawn read a few frames later) or at that
    // naming, whichever is later, and the others in it; the often named within 40 frames; no other; the scene's
    // environment instances fewer.
    const int e4 = frames.frame;
    const auto s4 = manager.stats();
    drop(g2075);
    timing_from = e4;
    for (int i = 0; i < 200 && out_of_scene(met) != met.size(); ++i) run();
    for (int i = 0; i < 10; ++i) run();
    timing_from = -1;
    const uint32_t without = environment;
    const auto s4b = manager.stats();
    int often_last = -1;
    size_t counted_against = 0;
    bool each = true;
    std::string times;
    for (const uint64_t o : met) {
      const auto ago = [&](const std::map<uint64_t, int>& m) { return m.count(o) != 0 ? m.at(o) - e4 : -1; };
      const int named_in = ago(named_first), counted_in = ago(counted_first), left_in = ago(out_at);
      times += " " + std::to_string(named_in) + "/" + std::to_string(counted_in) + "/" + std::to_string(left_in);
      if (counted_in >= 0) {
        ++counted_against;
        each = each && left_in >= 0 && left_in <= std::max(counted_in, 24 + 8) + 2;
      } else {
        each = each && left_in < 0;
      }
      if (in(often, o)) often_last = std::max(often_last, left_in < 0 ? 999 : left_in);
    }
    counted("E4, chain 2075 out of the frames again, the depth 5% farther");
    std::printf("its %zu groups met: a naming counts against %zu, out of our scene %zu (left %llu); per group, frames "
                "to its first naming / first counting / leaving:%s; the often named all out after %d frames; groups "
                "out %u; the scene's environment instances %u, then %u\n",
                met.size(), counted_against, out_of_scene(met),
                static_cast<unsigned long long>(s4b.groups_absent - s4.groups_absent), times.c_str(), often_last,
                manager.absent_groups(), with_all, without);
    check(counted_against >= met.size() - 2, "E4: a naming counts against fewer of chain 2075's groups than the grid meets");
    check(each, "E4: a group not out of our scene kAbsentFrames after the base pass last found it or at the naming that "
                "counts, or out with none");
    check(often_last >= 0 && often_last <= 40, "E4: a group named in most judgements not out of our scene within 40 frames");
    check(manager.absent_groups() == counted_against && s4b.groups_absent - s4.groups_absent == counted_against,
          "E4: another group left our scene, or one left more than once");
    check(without < with_all, "E4: the scene's environment instances not fewer once they left");

    // E5: chain 2075 back in the frames: its groups back by the base pass's next survey with nothing built, and they
    // stay.
    frames.more_games.push_back(&g2075);
    const auto s5 = manager.stats();
    int back5 = 0;
    while (out_of_scene(leaving) != 0 && back5 < 200) {
      frames.Run();
      ++back5;
    }
    for (int i = 0; i < 80; ++i) frames.Run();
    const auto s5b = manager.stats();
    std::printf("E5, chain 2075 back in the frames: its groups back in our scene after %d frames (back %llu), out again "
                "80 frames on %zu; the scene's environment instances %u (in E1: %u); %s\n",
                back5, static_cast<unsigned long long>(s5b.groups_back - s5.groups_back), out_of_scene(leaving),
                environment, with_all, built(s5, s5b).c_str());
    check(back5 <= 60 + kSightingSlack + 4 && s5b.groups_back - s5.groups_back == counted_against,
          "E5: chain 2075's groups not back by the base pass's next survey");
    check(out_of_scene(leaving) == 0 && manager.absent_groups() == 0, "E5: a group the game draws out of our scene");
    check(environment == with_all, "E5: the scene's environment instances not as in E1");
    check(s5b.groups_new == s5.groups_new && s5b.first_builds == s5.first_builds && s5b.blas_built == s5.blas_built,
          "E5: something built again");

    // E5b (build 63: the menu closed at a camera cut): the cut given at the present of the run's first frame (as the
    // add-on reads NPC Motion's count, after NoteFit), chain 2075 drawn in it and in the run's second frame (build 63b:
    // the game draws the menu's last frames in its reset run, session 99), NoteCutGoesOn at that one's present, then
    // out of the frames: every group of it in our scene out at once, no other; none back in the 20 frames after, while
    // the base pass's finds of the run's frames and the frames before are read; then drawn again: back by the base
    // pass's next survey, nothing built.
    frames.Run();
    const auto s6 = manager.stats();
    const size_t in_before = leaving.size() - out_of_scene(leaving);
    const uint32_t cut = manager.NoteCut();
    const size_t out_at_cut = out_of_scene(leaving);
    const uint32_t absent_at_cut = manager.absent_groups();
    const uint32_t environment_before = environment;
    frames.Run();
    manager.NoteCutGoesOn();
    drop(g2075);
    for (int i = 0; i < 20; ++i) frames.Run();
    const size_t out_after = out_of_scene(leaving);
    const uint32_t environment_after = environment;
    const auto s6b = manager.stats();
    frames.more_games.push_back(&g2075);
    int back6 = 0;
    while (out_of_scene(leaving) != 0 && back6 < 200) {
      frames.Run();
      ++back6;
    }
    for (int i = 0; i < 20; ++i) frames.Run();
    const auto s6c = manager.stats();
    std::printf("E5b, a camera cut, chain 2075 drawn in its two frames and then out of the frames (the depth 5%% farther, "
                "not fit): out at the cut %u "
                "groups (of its %zu, %zu in our scene before), groups out %u; 20 frames on its out %zu (back %llu), the "
                "scene's environment instances %u then %u; drawn again: back after %d frames (back %llu), out 20 frames "
                "on %zu; %s\n",
                cut, leaving.size(), in_before, absent_at_cut, out_after,
                static_cast<unsigned long long>(s6b.groups_back - s6.groups_back), environment_before,
                environment_after, back6, static_cast<unsigned long long>(s6c.groups_back - s6b.groups_back),
                out_of_scene(leaving), built(s6, s6c).c_str());
    check(in_before == leaving.size() && cut == leaving.size() && out_at_cut == leaving.size() &&
              absent_at_cut == leaving.size(),
          "E5b: chain 2075's groups not all out at the cut, or another group out");
    check(out_after == leaving.size() && s6b.groups_back == s6.groups_back,
          "E5b: a group back within 20 frames of the cut (a find of a frame before it)");
    check(environment_after < with_all, "E5b: the scene's environment instances not fewer after the cut");
    check(back6 <= 60 + kSightingSlack + 4 && out_of_scene(leaving) == 0 && manager.absent_groups() == 0,
          "E5b: chain 2075's groups not back by the base pass's next survey once drawn again");
    check(s6c.groups_new == s6.groups_new && s6c.first_builds == s6.first_builds && s6c.blas_built == s6.blas_built,
          "E5b: something built again");

    // E6: the pause menu's guard. The same groups drawn with the capture's depth until marked drawn where ours fit,
    // then out of the frames again with the depth 5% farther, as in E4 (as the world's groups in the menu, nearer than
    // its stage): they stay.
    farther = false;
    int marking = 0;
    while (marking < 400 && marked(leaving) != leaving.size()) {
      frames.Run();
      ++marking;
    }
    drop(g2075);
    farther = true;
    const std::string named0 = named(leaving);
    for (int i = 0; i < 150; ++i) frames.Run();
    bool stayed = true;
    for (const uint64_t g : leaving) stayed = stayed && !view_of(g).absent && manager.Ready(g);
    std::printf("E6, the same groups drawn with the capture's depth: marked drawn where ours fit in %d frames (%zu of "
                "%zu); out of the frames with the depth 5%% farther: in our scene 150 frames on: %s; named before %s, "
                "after %s; groups out %u\n",
                marking, marked(leaving), leaving.size(), stayed ? "yes" : "NO", named0.c_str(),
                named(leaving).c_str(), manager.absent_groups());
    check(marked(leaving) == leaving.size(), "E6: chain 2075's groups not all marked drawn where ours fit");
    check(stayed && manager.absent_groups() == 0, "E6: a group marked drawn where ours fit left our scene");
    frames.more_games.push_back(&g2075);

    frames.at_sun_draw = nullptr;
    frames.after_frame = nullptr;
    frames.sun_scene = false;
    scene.gpu.WaitIdle();
    for (ID3D12Resource* d : depths) d->Release();
    fit_heap->Release();
    ff7rt::scene_fit::Shutdown();
  }

  manager.Shutdown();
  const UINT64 errors = scene.gpu.DebugErrors();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
