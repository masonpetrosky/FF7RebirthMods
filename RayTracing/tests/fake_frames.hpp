// Frames as the game draws them, for the offline tests of the whole capture (tests/manager_test.cpp,
// masked_scene_test.cpp and sun_shadow_test.cpp): each frame one command list with a dispatch of each environment pass
// kind the manager wants, as the fake game's tables left them (tests/fake_game.hpp), the masked prepass and the base
// pass while they are drawn, and the characters and props (tests/fake_draws.hpp) while they are drawn and wanted, after
// a list of the sun's shadow passes' characters and props when given; then its submission, a lighting list when asked
// for, its present, and the GPU waited for. Each frame has a View of its
// own (its own View_StateFrameIndex, so its own ViewKey), as in game; the base pass's scene depth and View are the
// Kalm frame's.
// SPDX-License-Identifier: MIT

#pragma once

#include <filesystem>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "fake_draws.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "textures.hpp"

namespace ff7rt::test {

// A captured View as the add-on reads it (capture::ViewKey) in a frame of ours: its translation as captured, the frame
// index ours, so that each simulated frame is a frame and view of its own.
inline uint64_t FakeViewKey(const std::vector<uint8_t>& view, uint32_t frame) {
  float translation[3] = {};
  if (view.size() >= FF7RT_VIEW_PRE_VIEW_TRANSLATION + 12)
    memcpy(translation, view.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
  return capture::ViewKey(frame, translation);
}

// The capture's settings for the tests on the Kalm frame: room for its groups and its characters and props, a survey
// every second frame, and no check started by a spike of the sun's pass (the GPU's timing must not move the tests).
inline capture::Settings FakeSettings() {
  capture::Settings settings;
  settings.copies_mb = 64;
  settings.work_mb = 64;
  settings.soup_mb = 128;
  settings.blas_mb = 256;
  settings.scratch_mb = 128;
  settings.survey_every = 2;
  settings.coarsen_frames = 0;  // every cut taken at once, as the tests' streaming expects (manager_test's F sets it)
  settings.max_instances = 1 << 16;
  settings.spike_checks = false;
  return settings;
}

class FakeFrames {
 public:
  // `draws`, when given, are drawn in the frames that want them; `check` gets the frames' own failures.
  FakeFrames(Gpu& gpu, FakeGame& game, capture::Manager& manager, Checks& check, const FakeDraws* draws = nullptr)
      : gpu_(gpu), game_(game), manager_(manager), check_(check), draws_(draws) {
    QueryPerformanceFrequency(&frequency_);
  }
  ~FakeFrames() {
    compute::Release(frame_queries_);
    compute::Release(frame_stamps_);
    compute::Release(depth);
    compute::Release(view);
  }
  FakeFrames(const FakeFrames&) = delete;
  FakeFrames& operator=(const FakeFrames&) = delete;

  // The base pass's scene depth (a depth dump folder) and View (its constant buffer, a file); false without them.
  bool Load(const std::filesystem::path& depth_folder, const std::filesystem::path& view_file) {
    depth = DepthTexture(gpu_, depth_folder, &width, &height);
    view_bytes = ReadFile(view_file);
    // The frames replay this one view, so the last frame's jitter is this frame's: TemporalAAJitter's .zw = .xy (the
    // capture's own pair differ; reflections.hlsl's LastPixelByMotion takes their difference off the motion vectors).
    if (view_bytes.size() >= FF7RT_VIEW_TEMPORAL_AA_JITTER + 16)
      memcpy(view_bytes.data() + FF7RT_VIEW_TEMPORAL_AA_JITTER + 8, view_bytes.data() + FF7RT_VIEW_TEMPORAL_AA_JITTER,
             8);
    view = gpu_.Upload(view_bytes);
    if (depth == nullptr || view == nullptr) return false;
    depth_info.depth = depth;
    depth_info.srv_format = DXGI_FORMAT_R32_FLOAT;
    depth_info.view = view->GetGPUVirtualAddress();
    depth_info.globals = game_.bindings[static_cast<int>(PassKind::kBase)].globals;
    // $Globals' MassiveEnvironmentOrigin as the add-on reads it at the dispatch: the scenes' own copy of it.
    for (uint32_t a = 0; a < 3; ++a) {
      const uint32_t bits = game_.GlobalsWord(PassKind::kBase, 4 * a);
      memcpy(&depth_info.origin[a], &bits, 4);
    }
    depth_info.origin_read = game_.has[static_cast<int>(PassKind::kBase)];
    return true;
  }

  // The base pass's scene depth and View, and what the manager is given at it (the frame index and key the last
  // frame's).
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* view = nullptr;
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> view_bytes;
  capture::DepthInfo depth_info;

  // What a frame draws, each only while the manager wants it: the base pass, the masked prepass, the characters and
  // props, the environment's shadow mesh pass (when the fake game has one; before the base pass, as the game's
  // cascades run before it).
  bool base = true, masked = false, draws = true, shadow = true;
  // The frame's other environment chains (tests/kalm_scene.hpp, more_surveys), each a fake game with its own heap:
  // their culling, LOD and meshlet passes run after the main game's, and their masked prepass, albedo capture, shadow
  // mesh pass and base pass after its base pass, as the game runs every chain before the passes that draw them.
  std::vector<FakeGame*> more_games;
  // The sun's shadow passes' characters and props (tests/fake_draws.hpp, a shadow reference), when given: drawn while
  // the draws are, in a list of their own submitted before the frame's list, as Kalm runs its cascades before the base
  // pass (docs/recon.md, "The sun's shadow passes' draws").
  const FakeDraws* shadow_draws = nullptr;
  uint32_t shadow_records = 0;  // the last frame's shadow draws handed to the manager
  // When not 0, the frame's characters and props go into this many lists of their own (consecutive shares of the
  // draws), each closed and submitted before the frame's list, as Unreal's worker threads record a pass in several
  // lists; 0: in the frame's list.
  uint32_t draw_lists = 0;
  // Build 3 (7c): when set, the base pass is also drawn in a list of its own closed after the frame's list but
  // submitted before it (the game records lists on several threads and closes them in another order than it submits
  // them): the frame's list's base pass survey then finds each decode request done by that one.
  bool late_base_list = false;
  // When set, a split pass's second dispatch (FakeGame::SplitBatches) goes into a list of its own, closed and
  // submitted after the frame's list, as the game records a pass in several parallel lists (session 30: a capture
  // round ran in the first list to close alone, and the materials only the others drew were never captured).
  bool split_list = false;
  // A lighting list after the frame's list: the scene of the frame's view at the sun's draw, as in game (no pass).
  bool sun_scene = false;
  // With sun_scene: the sun's draw in the frame's own list instead, after its characters and props, as the game
  // records a frame of few draws in one list, lighting and all (a Queen's Blood match, 2026-12-08). other_heap_every,
  // when not 0: every such draw's descriptors in the draws' second heap (FakeDraws::AddHeap), which is not the one
  // bound at the sun's draw.
  bool one_list = false;
  uint32_t other_heap_every = 0;
  // When set, runs in that list where our pass would (after the scene, the game's heap bound), with the scene.
  std::function<void(ID3D12GraphicsCommandList*, const capture::Manager::SceneView&)> at_sun_draw;
  // The game's own compute dispatches around its mesh passes, when given: `fills` at the list's start (a chain
  // filling the buffers its mesh pass reads), `next_fills` after the mesh pass dispatches (the next batch's chain,
  // filling the same buffers anew: the game's shadow batches share them). With `replay` the manager is handed the
  // kept mesh pass dispatches before `next_fills`, as the add-on hands them before any compute dispatch of the game's
  // (Manager::ReplayKept); without, they wait for the list's close.
  std::function<void(ID3D12GraphicsCommandList*)> fills, next_fills;
  bool replay = false;
  std::function<void()> lighting;     // when set, runs after the frame's lists and before its present
  std::function<void()> after_frame;  // when set, runs once the GPU is done with a frame, before its checks are taken

  int frame = 0;                        // frames presented
  uint32_t game_frame = 0;              // the next frame's View_StateFrameIndex
  uint32_t frame_index = 0;             // the last frame's
  uint32_t scene_instances = 0;         // in the last frame's sun_scene
  double close_ms = 0, present_ms = 0;  // the manager's calls in the last frame: to its list's close, after it
  // When set, the draw lists (draw_lists) are timed inside: draw_lists_gpu_ms, the GPU time within them summed, which
  // is ours alone (the fake game's draws there are the manager's AtDraw calls, nothing on the GPU): the closes'
  // staging.
  bool time_frames = false;
  double draw_lists_gpu_ms = 0;
  std::vector<capture::CheckResult> checks;  // every check back so far

  // One frame.
  void Run() {
    if (time_frames && frame_queries_ == nullptr) {
      const D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kTimedLists, 0};
      if (SUCCEEDED(gpu_.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&frame_queries_))))
        frame_stamps_ = gpu_.Buffer(D3D12_HEAP_TYPE_READBACK, 16 * kTimedLists, D3D12_RESOURCE_FLAG_NONE);
    }
    uint32_t timed_lists = 0;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    gpu_.NewList(&allocator, &list);
    list->SetDescriptorHeaps(1, &game_.heap);
    if (fills) fills(list);
    LARGE_INTEGER t0, t1, t2, t3;
    QueryPerformanceCounter(&t0);
    frame_index = game_frame++;
    depth_info.view_frame = frame_index;
    depth_info.view_key = FakeViewKey(view_bytes, frame_index);
    ID3D12CommandAllocator* shadow_allocator = nullptr;
    ID3D12GraphicsCommandList* shadow_list = nullptr;
    shadow_records = 0;
    if (draws && shadow_draws != nullptr && !shadow_draws->draws.empty() && manager_.WantsDraws()) {
      gpu_.NewList(&shadow_allocator, &shadow_list);
      capture::ListWork shadow_work;
      for (const FakeDraw& f : shadow_draws->draws) {
        capture::DrawRecord r = shadow_draws->Record(f);
        r.view_frame = depth_info.view_frame;  // the cascades' Views have the base pass's frame and translation
        r.view_key = depth_info.view_key;
        manager_.AtDraw(&shadow_work, r);
        ++shadow_records;
      }
      manager_.AtClose(shadow_list, &shadow_work);
      shadow_list->Close();
      manager_.AtExecute(gpu_.queue(), &shadow_work);
      ID3D12CommandList* shadow_lists[] = {shadow_list};
      gpu_.queue()->ExecuteCommandLists(1, shadow_lists);
    }
    std::vector<std::pair<ID3D12CommandAllocator*, ID3D12GraphicsCommandList*>> draw_lists_made;
    if (draws && draw_lists != 0 && draws_ != nullptr && !draws_->draws.empty() && manager_.WantsDraws()) {
      const size_t n = draws_->draws.size();
      for (uint32_t k = 0; k < draw_lists; ++k) {
        const size_t first = n * k / draw_lists, last = n * (k + 1) / draw_lists;
        if (first == last) continue;
        ID3D12CommandAllocator* a = nullptr;
        ID3D12GraphicsCommandList* l = nullptr;
        gpu_.NewList(&a, &l);
        const bool timed = time_frames && frame_queries_ != nullptr && timed_lists < kTimedLists;
        if (timed) l->EndQuery(frame_queries_, D3D12_QUERY_TYPE_TIMESTAMP, 2 * timed_lists);
        capture::ListWork w;
        for (size_t i = first; i < last; ++i) {
          capture::DrawRecord r = draws_->Record(draws_->draws[i]);
          r.view_frame = depth_info.view_frame;
          r.view_key = depth_info.view_key;
          manager_.AtDraw(&w, r);
        }
        manager_.AtClose(l, &w);
        if (timed) {
          l->EndQuery(frame_queries_, D3D12_QUERY_TYPE_TIMESTAMP, 2 * timed_lists + 1);
          l->ResolveQueryData(frame_queries_, D3D12_QUERY_TYPE_TIMESTAMP, 2 * timed_lists, 2, frame_stamps_,
                              16 * timed_lists);
          ++timed_lists;
        }
        l->Close();
        manager_.AtExecute(gpu_.queue(), &w);
        ID3D12CommandList* ls[] = {l};
        gpu_.queue()->ExecuteCommandLists(1, ls);
        draw_lists_made.push_back({a, l});
      }
    }
    for (const PassKind kind : {PassKind::kCulling, PassKind::kLod, PassKind::kMeshlet})
      if (game_.has[static_cast<int>(kind)] && manager_.Wants(kind))
        manager_.AtChainDispatch(list, &work_, game_.bindings[static_cast<int>(kind)]);
    for (FakeGame* g : more_games) {
      list->SetDescriptorHeaps(1, &g->heap);
      for (const PassKind kind : {PassKind::kCulling, PassKind::kLod, PassKind::kMeshlet})
        if (g->has[static_cast<int>(kind)] && manager_.Wants(kind))
          manager_.AtChainDispatch(list, &work_, g->bindings[static_cast<int>(kind)]);
    }
    if (!more_games.empty()) list->SetDescriptorHeaps(1, &game_.heap);
    // (A split pass, FakeGame::SplitBatches: its second dispatch right after the first, as the game draws them, or
    // in a list of its own with split_list.)
    const int kMk = static_cast<int>(PassKind::kMasked), kAl = static_cast<int>(PassKind::kAlbedo);
    const bool masked_now = masked && manager_.Wants(PassKind::kMasked);
    const bool albedo_now = base && game_.has[kAl] && manager_.Wants(PassKind::kAlbedo);
    if (masked_now) {
      manager_.AtMaskedDispatch(&work_, game_.bindings[kMk], game_.heap);
      if (game_.has_split[kMk] && !split_list) manager_.AtMaskedDispatch(&work_, game_.split[kMk], game_.heap);
    }
    if (albedo_now) {
      manager_.AtAlbedoDispatch(&work_, game_.bindings[kAl], game_.heap);
      if (game_.has_split[kAl] && !split_list) manager_.AtAlbedoDispatch(&work_, game_.split[kAl], game_.heap);
    }
    if (shadow && game_.has[static_cast<int>(PassKind::kShadowMesh)] && manager_.Wants(PassKind::kShadowMesh))
      manager_.AtBaseDispatch(&work_, game_.bindings[static_cast<int>(PassKind::kShadowMesh)], game_.heap,
                              capture::DepthInfo{});
    if (base && game_.has[static_cast<int>(PassKind::kBase)] && manager_.Wants(PassKind::kBase))
      manager_.AtBaseDispatch(&work_, game_.bindings[static_cast<int>(PassKind::kBase)], game_.heap, depth_info);
    // The other chains' dispatches (the frame's depth and View go with the main game's base pass: DepthInfo{} here).
    const int kSh = static_cast<int>(PassKind::kShadowMesh), kBa = static_cast<int>(PassKind::kBase);
    for (FakeGame* g : more_games) {
      if (masked && g->has[kMk] && manager_.Wants(PassKind::kMasked))
        manager_.AtMaskedDispatch(&work_, g->bindings[kMk], g->heap);
      if (base && g->has[kAl] && manager_.Wants(PassKind::kAlbedo))
        manager_.AtAlbedoDispatch(&work_, g->bindings[kAl], g->heap);
      if (shadow && g->has[kSh] && manager_.Wants(PassKind::kShadowMesh))
        manager_.AtBaseDispatch(&work_, g->bindings[kSh], g->heap, capture::DepthInfo{});
      if (base && g->has[kBa] && manager_.Wants(PassKind::kBase))
        manager_.AtBaseDispatch(&work_, g->bindings[kBa], g->heap, capture::DepthInfo{});
    }
    if (replay) manager_.ReplayKept(list, &work_, &game_.heap, 1);
    if (next_fills) next_fills(list);
    if (draws && draw_lists == 0 && draws_ != nullptr && !draws_->draws.empty() && manager_.WantsDraws()) {
      uint32_t n = 0;
      for (const FakeDraw& f : draws_->draws) {
        capture::DrawRecord r = draws_->Record(f, other_heap_every != 0 && ++n % other_heap_every == 0 ? 1 : 0);
        r.view_frame = depth_info.view_frame;
        r.view_key = depth_info.view_key;
        manager_.AtDraw(&work_, r);
      }
    }
    const bool one_built = sun_scene && one_list && SunDraw(list, &work_);
    manager_.AtClose(list, &work_);
    QueryPerformanceCounter(&t1);
    list->Close();
    QueryPerformanceCounter(&t2);
    ID3D12CommandAllocator* base_allocator = nullptr;
    ID3D12GraphicsCommandList* base_list = nullptr;
    if (late_base_list && base && manager_.Wants(PassKind::kBase)) {
      gpu_.NewList(&base_allocator, &base_list);
      base_list->SetDescriptorHeaps(1, &game_.heap);
      capture::ListWork base_work;
      manager_.AtBaseDispatch(&base_work, game_.bindings[static_cast<int>(PassKind::kBase)], game_.heap,
                              capture::DepthInfo{});
      manager_.AtClose(base_list, &base_work);
      base_list->Close();
      manager_.AtExecute(gpu_.queue(), &base_work);
      ID3D12CommandList* base_lists[] = {base_list};
      gpu_.queue()->ExecuteCommandLists(1, base_lists);
    }
    manager_.AtExecute(gpu_.queue(), &work_);
    if (sun_scene && one_list) scene_instances = one_built ? manager_.SceneInstances(depth_info.view_key) : 0;
    ID3D12CommandList* lists[] = {list};
    gpu_.queue()->ExecuteCommandLists(1, lists);
    ID3D12CommandAllocator* split_allocator = nullptr;
    ID3D12GraphicsCommandList* second_list = nullptr;
    const bool split_masked = split_list && masked_now && game_.has_split[kMk];
    const bool split_albedo = split_list && albedo_now && game_.has_split[kAl];
    if (split_masked || split_albedo) {
      gpu_.NewList(&split_allocator, &second_list);
      second_list->SetDescriptorHeaps(1, &game_.heap);
      capture::ListWork split_work;
      if (split_masked) manager_.AtMaskedDispatch(&split_work, game_.split[kMk], game_.heap);
      if (split_albedo) manager_.AtAlbedoDispatch(&split_work, game_.split[kAl], game_.heap);
      manager_.AtClose(second_list, &split_work);
      second_list->Close();
      manager_.AtExecute(gpu_.queue(), &split_work);
      ID3D12CommandList* split_lists[] = {second_list};
      gpu_.queue()->ExecuteCommandLists(1, split_lists);
    }
    ID3D12CommandAllocator* sun_allocator = nullptr;
    ID3D12GraphicsCommandList* sun_list = nullptr;
    if (sun_scene && !one_list) SunScene(&sun_allocator, &sun_list);
    if (lighting) lighting();
    manager_.AtPresent();
    QueryPerformanceCounter(&t3);
    close_ms = 1e3 * (t1.QuadPart - t0.QuadPart) / frequency_.QuadPart;
    present_ms = 1e3 * (t3.QuadPart - t2.QuadPart) / frequency_.QuadPart;
    gpu_.WaitIdle();
    draw_lists_gpu_ms = 0;
    if (timed_lists != 0) {
      uint64_t* t = nullptr;
      UINT64 ticks = 1;
      gpu_.queue()->GetTimestampFrequency(&ticks);
      if (SUCCEEDED(frame_stamps_->Map(0, nullptr, reinterpret_cast<void**>(&t)))) {
        for (uint32_t i = 0; i < timed_lists; ++i)
          if (t[2 * i + 1] > t[2 * i]) draw_lists_gpu_ms += double(t[2 * i + 1] - t[2 * i]) * 1e3 / double(ticks);
        frame_stamps_->Unmap(0, nullptr);
      }
    }
    for (IUnknown* u :
         std::initializer_list<IUnknown*>{list, allocator, sun_list, sun_allocator, shadow_list, shadow_allocator,
                                          base_list, base_allocator, second_list, split_allocator})
      compute::Release(u);
    for (auto& [a, l] : draw_lists_made) {
      compute::Release(l);
      compute::Release(a);
    }
    EndFrame();
  }

  // A present after lists the test recorded and submitted itself: the GPU waited for, as at the end of Run.
  void Present() {
    manager_.AtPresent();
    gpu_.WaitIdle();
    EndFrame();
  }

  // Frames until `done` holds after one, at most `most`; when it never does, a failed check naming `what`.
  bool RunUntil(const std::function<bool()>& done, int most, const std::string& what) {
    for (int i = 0; i < most; ++i) {
      Run();
      if (done()) return true;
    }
    check_(false, what + ": not within " + std::to_string(most) + " frames");
    return false;
  }

  // A check asked for and frames until it is back (at most 20): the check, or an empty one.
  capture::CheckResult Check(const std::string& what) {
    const size_t before = checks.size();
    manager_.RequestCheck();
    RunUntil([&]() { return checks.size() > before; }, 20, what);
    return checks.size() > before ? checks.back() : capture::CheckResult{};
  }

 private:
  static constexpr uint32_t kTimedLists = 32;
  ID3D12QueryHeap* frame_queries_ = nullptr;
  ID3D12Resource* frame_stamps_ = nullptr;

  // The frame's lighting list: the scene of its view at the sun's draw.
  void SunScene(ID3D12CommandAllocator** allocator, ID3D12GraphicsCommandList** list) {
    gpu_.NewList(allocator, list);
    (*list)->SetDescriptorHeaps(1, &game_.heap);  // the game's heap, bound as in its lighting list
    capture::ListWork work;
    const bool built = SunDraw(*list, &work);
    manager_.AtClose(*list, &work);
    (*list)->Close();
    manager_.AtExecute(gpu_.queue(), &work);  // its characters and props chosen (build 3 (2))
    ID3D12CommandList* lists[] = {*list};
    gpu_.queue()->ExecuteCommandLists(1, lists);
    scene_instances = built ? manager_.SceneInstances(depth_info.view_key) : 0;
  }

  // The sun's draw in `list`, the game's heap bound there: the scene of the frame's view (no pass).
  bool SunDraw(ID3D12GraphicsCommandList* list, capture::ListWork* work) {
    capture::Manager::SceneView scene;
    std::string why;
    const bool built = manager_.AtLightDraw(list, work, view->GetGPUVirtualAddress(), depth_info.view_key, &scene, &why,
                                            capture::Manager::kSunPass, game_.heap);
    check_(built, "the sun's draw has no scene: " + why);
    if (built && at_sun_draw) at_sun_draw(list, scene);
    manager_.AtPassDone(list, work);
    return built;
  }

  void EndFrame() {
    if (after_frame) after_frame();
    for (capture::CheckResult& c : manager_.TakeChecks()) checks.push_back(std::move(c));
    ++frame;
  }

  Gpu& gpu_;
  FakeGame& game_;
  capture::Manager& manager_;
  Checks& check_;
  const FakeDraws* draws_;
  capture::ListWork work_;  // for every frame's list in turn
  LARGE_INTEGER frequency_ = {};
};

}  // namespace ff7rt::test
