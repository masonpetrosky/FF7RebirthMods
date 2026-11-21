// The Kalm frame's scene that the tests of our passes trace (tests/sun_shadow_test.cpp, ao_test.cpp, albedo_test.cpp):
// the fake game of Kalm's groups (a survey reference, tools/export_survey_reference.py), its characters and props (a
// draws reference, tools/export_draws_reference.py) drawn in frames as the game draws them (tests/fake_frames.hpp),
// the frame's scene depth and View, and the capture manager with the groups built.
// SPDX-License-Identifier: MIT

#pragma once

#include <memory>
#include <string>

#include "capture_manager.hpp"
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

  KalmScene() = default;
  KalmScene(const KalmScene&) = delete;
  KalmScene& operator=(const KalmScene&) = delete;

  FakeFrames& frames() { return *frames_; }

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
    frames_ = std::make_unique<FakeFrames>(gpu, game, manager, check, &draws);
    frames_->split_list = split_lists;
    if (!frames_->Load(depth_folder, view_file)) {
      *error = "no scene depth or View";
      return false;
    }
    width = frames_->width;
    height = frames_->height;
    if (!manager.Initialize(gpu.device, settings, error)) {
      *error = "manager: " + *error;
      return false;
    }
    const auto& elements = game.expected[static_cast<int>(PassKind::kCulling)].elements;
    frames_->RunUntil(
        [&]() {
          for (const auto& [e, x] : elements)
            if (!manager.Ready(x.fingerprint)) return false;
          return true;
        },
        300, "the groups built");
    return true;
  }

  // Whether every masked draw of `d` has its mask copied.
  bool MasksIn(const FakeDraws& d) {
    for (const FakeDraw& f : d.draws)
      if (f.masked() && manager.DrawMaskSlot(FakeDraws::Section(f)) == ~0u) return false;
    return true;
  }

  // Checks (at most `rounds`) until one has the characters and props and, with `masks`, every masked draw's mask is in
  // (the add-on copies a few a list, and draws are taken in a check's frame). Our passes' rays then trace the last
  // check's TLAS, before more frames run (its characters' BLASes are still in their quarantine).
  void CheckWithDraws(int rounds, bool masks) {
    for (int round = 0; round < rounds; ++round) {
      const size_t before = frames_->checks.size();
      frames_->Check("a check with the characters and props");
      if (frames_->checks.size() > before && (masks ? MasksIn(draws) : frames_->checks.back().draw_instances != 0))
        break;
    }
    check(!frames_->checks.empty() && frames_->checks.back().draw_instances != 0,
          "no check with the characters and props");
  }

 private:
  std::unique_ptr<FakeFrames> frames_;  // after the members it refers to: destroyed before them
};

}  // namespace ff7rt::test
