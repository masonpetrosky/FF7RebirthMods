// Offline test of the masked surfaces end to end (docs/plan.md, stage 0 "Foliage and other masked materials") on the
// Kalm frame's masked group (control points 72963: its culling chain 3759/3792/3814, its base pass 11650 and its masked
// prepass 4564, made one fake game by tools/export_survey_reference.py and tools/export_masks_reference.py): the capture
// builds the group, then the check against the frame's own depth (after the prepass, so with the game's foliage cut
// out) runs twice: without the masks (the masked prepass not drawn: every instance forced opaque) and with them.
// masked_scene_test <fake game> <depth folder> <View cbuffer> [--gbv] [--image <prefix>]
//   The masks: exactly the materials the batch reads, captured; the mesh records written with them. The check with
//   the masks: the samples where ours is nearer than the game's depth (our solid cards in front of what the game
//   shows through them) fall by at least 60%, every one left was nearer without the masks too (cutting out only
//   removes), and the samples within 1% change by at most 10%. Kalm's depth comes from the game's dithered test
//   (opacity against blue noise; the capture ran without the Vegetation and Hair Fix), ours from a plain one at 0.5,
//   so where the opacity lies between 0 and 1 the two keep different pixels: a speckle of nearer samples stays
//   (2026-11-08: 1,126 nearer without the masks, 306 with them, 0 new; within 1,136 and 1,050).
//   --image <prefix>: both checks' distances as <prefix>_opaque.bin and <prefix>_masked.bin (tools/check_image.py).
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"
#include "scene.hpp"

namespace {

using ff7rt::PassKind;

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 4) {
    std::printf("usage: masked_scene_test <fake game> <depth folder> <View cbuffer> [--gbv] [--image <prefix>]\n");
    return 2;
  }
  bool gbv = false;
  std::string image;
  for (int i = 4; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image = argv[++i];
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::printf("no device\n");
    return 2;
  }
  ff7rt::test::FakeGame game;
  std::string error;
  if (!game.Build(gpu, argv[1], &error)) {
    std::printf("fake game: %s\n", error.c_str());
    return 2;
  }
  const int kB = static_cast<int>(PassKind::kBase), kMk = static_cast<int>(PassKind::kMasked);
  if (!game.has[kMk]) {
    std::printf("the fake game has no masked prepass\n");
    return 2;
  }
  uint32_t width = 0, height = 0;
  ID3D12Resource* depth = ff7rt::test::DepthTexture(gpu, argv[2], &width, &height);
  const std::vector<uint8_t> view_bytes = ff7rt::test::ReadFile(argv[3]);
  ID3D12Resource* view = gpu.Upload(view_bytes);
  if (depth == nullptr || view == nullptr) {
    std::printf("no depth or View\n");
    return 2;
  }
  ff7rt::capture::DepthInfo depth_info;
  depth_info.depth = depth;
  depth_info.srv_format = DXGI_FORMAT_R32_FLOAT;
  depth_info.view = view->GetGPUVirtualAddress();
  depth_info.globals = game.bindings[kB].globals;

  ff7rt::capture::Settings settings;
  settings.copies_mb = 64;
  settings.work_mb = 64;
  settings.soup_mb = 128;
  settings.blas_mb = 256;
  settings.scratch_mb = 128;
  settings.survey_every = 2;
  settings.max_instances = 1 << 16;
  settings.check_image = true;  // compared sample by sample
  settings.mask_slots = 256;
  ff7rt::capture::Manager manager;
  if (!manager.Initialize(gpu.device, settings, &error)) {
    std::printf("manager: %s\n", error.c_str());
    return 2;
  }
  int wrong = 0;
  const auto check = [&](bool ok, const std::string& what) {
    if (!ok && ++wrong <= 40) std::printf("  FAIL: %s\n", what.c_str());
  };

  ID3D12Fence* idle = nullptr;
  gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&idle));
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  ff7rt::capture::ListWork work;
  int frame = 0;
  bool masked_drawn = false;
  bool lighting = false;  // a lighting list after the frame's (the sun's draw builds the view's scene)
  uint32_t scene_instances = 0;
  std::vector<ff7rt::capture::CheckResult> checks;
  const auto run_frame = [&]() {
    ID3D12CommandAllocator* allocator = nullptr;
    gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    ID3D12GraphicsCommandList* list = nullptr;
    gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list));
    list->SetDescriptorHeaps(1, &game.heap);
    depth_info.view_frame = static_cast<uint32_t>(frame);  // the frame's View as the add-on reads it
    depth_info.view_key = ff7rt::test::FakeViewKey(view_bytes, depth_info.view_frame);
    for (const PassKind kind : {PassKind::kCulling, PassKind::kLod, PassKind::kMeshlet})
      if (manager.Wants(kind)) manager.AtChainDispatch(list, &work, game.bindings[static_cast<int>(kind)]);
    if (masked_drawn && manager.Wants(PassKind::kMasked)) manager.AtMaskedDispatch(&work, game.bindings[kMk], game.heap);
    if (manager.Wants(PassKind::kBase)) manager.AtBaseDispatch(&work, game.bindings[kB], game.heap, depth_info);
    manager.AtClose(list, &work);
    list->Close();
    manager.AtExecute(gpu.queue(), &work);
    ID3D12CommandList* lists[] = {list};
    gpu.queue()->ExecuteCommandLists(1, lists);
    ID3D12CommandAllocator* sun_allocator = nullptr;
    ID3D12GraphicsCommandList* sun_list = nullptr;
    if (lighting) {  // the frame's lighting list: its view's scene at the sun's draw, as in game (no pass here)
      gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&sun_allocator));
      gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, sun_allocator, nullptr, IID_PPV_ARGS(&sun_list));
      ff7rt::capture::ListWork sun_work;
      ff7rt::capture::Manager::SceneView scene;
      std::string why;
      check(manager.AtSunDraw(sun_list, &sun_work, view->GetGPUVirtualAddress(), depth_info.view_key, &scene, &why),
            "the sun's draw has no scene: " + why);
      manager.AtSunPassDone(sun_list, &sun_work);
      manager.AtClose(sun_list, &sun_work);
      sun_list->Close();
      manager.AtExecute(gpu.queue(), &sun_work);
      ID3D12CommandList* sun_lists[] = {sun_list};
      gpu.queue()->ExecuteCommandLists(1, sun_lists);
      scene_instances = scene.instances;
    }
    manager.AtPresent();
    gpu.queue()->Signal(idle, frame + 1);
    idle->SetEventOnCompletion(frame + 1, event);
    WaitForSingleObject(event, 60000);
    list->Release();
    allocator->Release();
    if (sun_list != nullptr) {
      sun_list->Release();
      sun_allocator->Release();
    }
    for (auto& c : manager.TakeChecks()) checks.push_back(std::move(c));
    ++frame;
  };
  const auto run_until = [&](const auto& done, int most, const char* what) {
    for (int i = 0; i < most && !done(); ++i) run_frame();
    check(done(), std::string(what) + " not reached in " + std::to_string(most) + " frames");
  };
  const auto run_check = [&](const char* what) {
    const size_t before = checks.size();
    manager.RequestCheck();
    run_until([&]() { return checks.size() > before; }, 20, what);
    return checks.size() > before ? checks.back() : ff7rt::capture::CheckResult{};
  };
  const auto save = [&](const ff7rt::capture::CheckResult& c, const char* suffix) {
    if (image.empty() || c.image.empty()) return;
    std::ofstream out(image + suffix, std::ios::binary);
    const uint32_t size[2] = {c.samples_x, c.samples_y};
    out.write(reinterpret_cast<const char*>(size), 8);
    out.write(reinterpret_cast<const char*>(c.image.data()), c.image.size() * 4);
  };

  // The group the base pass draws (element 0) built; the check without masks.
  const uint64_t fp = game.expected[kB].elements.begin()->second.fingerprint;
  run_until([&]() { return manager.Ready(fp); }, 300, "the group built");
  const ff7rt::capture::CheckResult opaque = run_check("the check without masks");
  save(opaque, "_opaque.bin");

  // The masked prepass drawn: its masks captured and the records written with them; the check again.
  masked_drawn = true;
  run_until([&]() { return manager.stats().masks_masked > 0; }, 100, "the masks captured");
  for (int i = 0; i < 5; ++i) run_frame();  // the records written at a close after the round's readback
  const ff7rt::capture::CheckResult masked = run_check("the check with masks");
  save(masked, "_masked.bin");
  // Again against the scene the sun's draw builds: its masked instances read the same records and masks, so the
  // same numbers, sample for sample.
  lighting = true;
  const ff7rt::capture::CheckResult masked_sun = run_check("the check with masks against the sun's scene");
  lighting = false;
  check(manager.stats().checks_sun_scene == 1, "the check did not trace the sun's scene");
  check(masked_sun.within == masked.within && masked_sun.farther == masked.farther &&
            masked_sun.nearer == masked.nearer && masked_sun.image == masked.image && scene_instances == masked.instances,
        "the check with masks against the sun's scene (" + std::to_string(scene_instances) + " instances) differs");

  const ff7rt::capture::Manager::Stats st = manager.stats();
  uint32_t table = 0;
  std::vector<uint32_t> slots;
  check(manager.MasksOf(fp, &table, &slots) && slots.size() == 6,
        "the group holds " + std::to_string(slots.size()) + " masks, not the 6 its batch reads");
  check(st.masks_masked == 6 && st.masks_opaque == 0 && st.masks_transparent == 0,
        "masks captured: " + std::to_string(st.masks_masked) + " masked, " + std::to_string(st.masks_opaque) +
            " opaque, " + std::to_string(st.masks_transparent) + " transparent");
  check(manager.RecordsOf(fp) != 0xFFFFFFFFu, "no mesh records");
  check(masked.nearer * 10 <= opaque.nearer * 4, "ours nearer: " + std::to_string(masked.nearer) +
                                                     " with the masks, " + std::to_string(opaque.nearer) + " without");
  check(masked.within * 10 >= opaque.within * 9 && masked.within * 10 <= opaque.within * 11,
        "within 1%: " + std::to_string(masked.within) + " with the masks, " + std::to_string(opaque.within) +
            " without");
  // Per sample: a nearer one with the masks was nearer without them.
  uint32_t new_nearer = 0;
  const auto nearer_at = [](const std::vector<float>& image, size_t i) {
    const float ours = image[2 * i], theirs = image[2 * i + 1];
    return ours > 0 && theirs > 0 && (ours - theirs) / theirs < -0.01f;
  };
  check(opaque.image.size() == masked.image.size() && !opaque.image.empty(), "no check images");
  for (size_t i = 0; 2 * i + 1 < masked.image.size() && 2 * i + 1 < opaque.image.size(); ++i)
    new_nearer += nearer_at(masked.image, i) && !nearer_at(opaque.image, i);
  check(new_nearer == 0, std::to_string(new_nearer) + " samples nearer with the masks only");
  std::printf("check without masks: %u samples, within 1%% %u, farther %u, nearer %u, no hit %u\n", opaque.samples,
              opaque.within, opaque.farther, opaque.nearer, opaque.game_hit_ours_missed);
  std::printf("check with masks:    %u samples, within 1%% %u, farther %u, nearer %u, no hit %u\n", masked.samples,
              masked.within, masked.farther, masked.nearer, masked.game_hit_ours_missed);
  std::printf("check with masks against the sun's scene: within 1%% %u, farther %u, nearer %u (sample for sample as "
              "against its own: %s)\n",
              masked_sun.within, masked_sun.farther, masked_sun.nearer, masked_sun.image == masked.image ? "yes" : "NO");
  std::printf("masks: %llu rounds (%llu claimed), %llu masked; %u frames\n",
              static_cast<unsigned long long>(st.mask_rounds), static_cast<unsigned long long>(st.mask_rounds_claimed),
              static_cast<unsigned long long>(st.masks_masked), frame);

  manager.Shutdown();
  idle->Release();
  CloseHandle(event);
  depth->Release();
  view->Release();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return wrong == 0 && errors == 0 ? 0 : 1;
}
