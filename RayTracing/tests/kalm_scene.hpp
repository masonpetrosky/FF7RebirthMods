// The Kalm frame's scene that the tests of our passes trace (tests/sun_shadow_test.cpp, ao_test.cpp, albedo_test.cpp):
// the fake game of Kalm's groups (a survey reference, tools/export_survey_reference.py), its characters and props (a
// draws reference, tools/export_draws_reference.py) drawn in frames as the game draws them (tests/fake_frames.hpp),
// the frame's scene depth and View, and the capture manager with the groups built.
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <string>

#include "capture/capture_manager.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"

namespace ff7rt::test {

class KalmScene {
 public:
  Gpu gpu;
  FakeGame game;
  SharedPrimitives primitives;  // the base pass's and the shadow passes' draws of a character share one
  FakeDraws draws, shadow_draws;
  Checks check;
  capture::Manager manager;
  uint32_t width = 0, height = 0;  // the scene depth's
  // Set before Open: the masked prepass and the albedo capture each drawn as two dispatches (FakeGame::SplitBatches),
  // as the game draws a group's meshes in several, the first with `split_share` of every batch's entries.
  bool split_captures = false;
  double split_share = 0.5;
  // With split_captures: the second dispatches in a list of their own (FakeFrames::split_list).
  bool split_lists = false;
  // Set before Open: the frame's other environment chains, a survey reference each (tools/export_chains_f8775.sh:
  // Kalm's main view draws its environment in nine base pass dispatches, the main survey reference holds one), replayed
  // in every frame beside the main game (FakeFrames::more_games); Open then waits for the groups their base passes draw
  // too, with the add-on's own memory budgets (the whole view does not fit the tests' smaller ones; the room for
  // instances as Open's settings say, when they say anything of it).
  std::vector<std::string> more_surveys;
  std::vector<std::unique_ptr<FakeGame>> more_games;

  KalmScene() = default;
  KalmScene(const KalmScene&) = delete;
  KalmScene& operator=(const KalmScene&) = delete;

  FakeFrames& frames() { return *frames_; }

  uint32_t scratch_mb = 0;  // the pool for the BLAS builds' scratch, when not 0 (CheckBatches)

  // The device (`gbv`: GPU-based validation; `debug_layer` false: none, for GPU times as in the game), the fake game,
  // its draws (and the shadow passes' from `shadow_folder` when given), the frames with the scene depth (from
  // `depth_folder`) and the View (`view_file`), and the manager with `settings`; then frames until every group is
  // built. False with `error` when something is missing.
  bool Open(const std::string& survey, const std::string& depth_folder, const std::string& view_file,
            const std::string& draws_folder, bool gbv, std::string* error, const std::string& shadow_folder = "",
            bool debug_layer = true, const capture::Settings& settings = FakeSettings()) {
    if (!gpu.Init(gbv, debug_layer)) {
      *error = "no device";
      return false;
    }
    survey_ = survey;
    if (!game.Build(gpu, survey, error) || !draws.Load(gpu, draws_folder, error, &primitives, false, &game.arena) ||
        (!shadow_folder.empty() && !shadow_draws.Load(gpu, shadow_folder, error, &primitives, true, &game.arena))) {
      *error = "fake game: " + *error;
      return false;
    }
    if (split_captures)
      for (const auto& [kind, stride] : {std::pair{PassKind::kMasked, 4u}, std::pair{PassKind::kAlbedo, 1u}})
        if (game.has[static_cast<int>(kind)] && !game.SplitBatches(gpu, kind, stride, split_share)) {
          *error = "fake game: a pass's batches could not be split";
          return false;
        }
    for (const std::string& more : more_surveys) {
      more_games.push_back(std::make_unique<FakeGame>());
      if (!more_games.back()->Build(gpu, more, error)) {
        *error = "fake game " + more + ": " + *error;
        return false;
      }
    }
    frames_ = std::make_unique<FakeFrames>(gpu, game, manager, check, &draws);
    frames_->split_list = split_lists;
    for (const auto& g : more_games) frames_->more_games.push_back(g.get());
    if (!frames_->Load(depth_folder, view_file)) {
      *error = "no scene depth or View";
      return false;
    }
    width = frames_->width;
    height = frames_->height;
    return Start(settings, error);
  }

  // The manager with `settings` (with more chains at least the add-on's own budgets; `blas_mb` instead when not 0),
  // then frames until every group is built. Again, once it is shut down: the same scene anew.
  bool Start(const capture::Settings& settings, std::string* error, uint32_t blas_mb = 0) {
    capture::Settings budgets = settings;
    if (!more_games.empty()) {  // the add-on's defaults (FF7RebirthRayTracing.ini)
      budgets.copies_mb = std::max(budgets.copies_mb, 128u);
      budgets.work_mb = std::max(budgets.work_mb, 128u);
      budgets.soup_mb = std::max(budgets.soup_mb, 512u);
      budgets.blas_mb = std::max(budgets.blas_mb, 768u);
      if (budgets.max_instances == FakeSettings().max_instances)
        budgets.max_instances = capture::Settings{}.max_instances;
    }
    if (blas_mb != 0) budgets.blas_mb = blas_mb;
    if (scratch_mb != 0) budgets.scratch_mb = scratch_mb;
    if (!manager.Initialize(gpu.device, budgets, error)) {
      *error = "manager: " + *error;
      return false;
    }
    // The groups to wait for: the main game's culled ones (its base pass draws them all), and the ones the other
    // chains' base passes draw (a chain also culls groups no base pass of the frame draws: hidden in this view, never
    // decoded here).
    std::vector<uint64_t> wanted;
    for (const auto& [e, x] : game.expected[static_cast<int>(PassKind::kCulling)].elements)
      wanted.push_back(x.fingerprint);
    for (const auto& g : more_games)
      for (const auto& [e, x] : g->expected[static_cast<int>(PassKind::kBase)].elements)
        wanted.push_back(x.fingerprint);
    frames_->RunUntil(
        [&]() {
          for (const uint64_t fp : wanted)
            if (!manager.Ready(fp)) return false;
          return true;
        },
        more_games.empty() ? 300 : 900, "the groups built");
    return true;
  }

  // No batch of characters and props was left out for want of room, however small the pool for their builds' scratch:
  // with `scratch_mb` set, too small for all of a frame's people at once, the builds must have taken turns in it
  // (accel::ScratchTurns). Until 2026-12-26 such a batch was dropped whole, and with it the people of Chapter 12's
  // flight from our light, in one frame and not in the next.
  void CheckBatches() {
    const capture::Manager::Stats st = manager.stats();
    std::printf("batches of characters and props left out %llu; their builds took turns in the scratch %llu times\n",
                static_cast<unsigned long long>(st.batches_refused), static_cast<unsigned long long>(st.scratch_turns));
    check(st.batches_refused == 0, "a batch of characters and props was left out for want of room");
    check(scratch_mb == 0 || st.scratch_turns != 0, "the scratch had room for all: nothing tested");
  }

  // Frames until the environment's structures are all copied into the room they take, and what they had is free again:
  // their addresses stay from then on. `each` runs after every frame.
  void Compact(const std::function<void()>& each = nullptr) {
    for (int i = 0, still = 0; i < 400 && still < 40; ++i) {
      frames_->Run();
      if (each) each();
      still = manager.compactions_left() == 0 ? still + 1 : 0;
    }
  }

  // Lines of a reference file that begin with `word`.
  static size_t CountLines(const std::filesystem::path& file_path, const char* first) {
    std::ifstream file(file_path);
    std::string line, word;
    size_t n = 0;
    while (std::getline(file, line)) {
      std::istringstream words(line);
      n += words >> word && word == first;
    }
    return n;
  }

  // The environment's masks, where the survey references have a masked prepass (a "masked" folder,
  // tools/export_masks_reference.py; Kalm's chain 3720, the bar's 2200, 2298 and 2438): the prepass drawn from here on
  // (tests/masked_scene_test.cpp), frames until each mask the references list is captured (opaque and transparent
  // ones too), then the frames that write the mesh records at a close after the round's readback. Without it every
  // environment instance is forced opaque: a masked plant's cards block rays whole. Returns the masks waited for.
  size_t CaptureMasks() {
    size_t masks = CountLines(std::filesystem::path(survey_) / "masked" / "expected.txt", "mask");
    for (const std::string& more : more_surveys)
      masks += CountLines(std::filesystem::path(more) / "masked" / "expected.txt", "mask");
    if (masks == 0) return 0;
    frames_->masked = true;
    frames_->RunUntil(
        [&]() {
          const capture::Manager::Stats st = manager.stats();
          return st.masks_masked + st.masks_opaque + st.masks_transparent >= masks;
        },
        more_surveys.empty() ? 200 : 400, "the masked chains' masks captured");
    for (int i = 0; i < 5; ++i) frames_->Run();
    return masks;
  }

  // The last check's scene's character and prop instances (after its environment's, `c`'s): those the TLAS holds
  // (`active`: a BLAS, a mask), those with the BLAS and transform of one before them (`stacked`: the same section
  // placed twice where it stands, as a prop drawn in the base pass and in shadow passes was before build 51), and
  // those with only the transform of one before them (`alike`: another BLAS placed exactly so, as a mesh's other
  // sections are).
  struct DrawInstanceCounts {
    uint32_t active = 0, stacked = 0, alike = 0;
  };
  DrawInstanceCounts CountDrawInstances(const capture::CheckResult& c) {
    DrawInstanceCounts n;
    if (manager.instances() == nullptr || c.draw_instances == 0) return n;
    const size_t first = static_cast<size_t>(manager.instances_offset() / 64) + c.instances;
    const std::vector<D3D12_RAYTRACING_INSTANCE_DESC> descs =
        gpu.ReadArray<D3D12_RAYTRACING_INSTANCE_DESC>(manager.instances(), first + capture::Manager::kSceneDrawSlots);
    std::set<std::vector<uint32_t>> seen, placed;
    for (size_t i = first; i < descs.size(); ++i) {
      const D3D12_RAYTRACING_INSTANCE_DESC& d = descs[i];
      if (d.InstanceMask == 0 || d.AccelerationStructure == 0) continue;
      ++n.active;
      std::vector<uint32_t> key(14);
      memcpy(key.data(), d.Transform, 48);
      const bool same_place = !placed.insert(std::vector<uint32_t>(key.begin(), key.begin() + 12)).second;
      key[12] = static_cast<uint32_t>(d.AccelerationStructure);
      key[13] = static_cast<uint32_t>(d.AccelerationStructure >> 32);
      if (!seen.insert(std::move(key)).second) ++n.stacked;
      else n.alike += same_place;
    }
    return n;
  }

  // Whether every masked draw of `d` has its mask copied.
  bool MasksIn(const FakeDraws& d) {
    for (const FakeDraw& f : d.draws)
      if (f.masked() && manager.DrawMaskSlot(FakeDraws::Section(f)) == ~0u) return false;
    return true;
  }

  // Checks (at most `rounds`) until one has the characters and props and, with `masks`, every masked draw's mask is in
  // (the add-on copies a few a list, and draws are taken in a check's frame; the shadow passes' too when the frames
  // draw them). Our passes' rays then trace the last check's TLAS, before more frames run (its characters' BLASes are
  // still in their quarantine).
  void CheckWithDraws(int rounds, bool masks) {
    for (int round = 0; round < rounds; ++round) {
      const size_t before = frames_->checks.size();
      frames_->Check("a check with the characters and props");
      if (frames_->checks.size() > before &&
          (masks ? MasksIn(draws) && (frames_->shadow_draws == nullptr || MasksIn(*frames_->shadow_draws))
                 : frames_->checks.back().draw_instances != 0))
        break;
    }
    check(!frames_->checks.empty() && frames_->checks.back().draw_instances != 0,
          "no check with the characters and props");
  }

 private:
  std::string survey_;                  // Open's main survey reference
  std::unique_ptr<FakeFrames> frames_;  // after the members it refers to: destroyed before them
};

}  // namespace ff7rt::test
