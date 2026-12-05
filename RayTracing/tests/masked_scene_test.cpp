// Offline test of the masked surfaces end to end (docs/plan.md, stage 0 "Foliage and other masked materials") on the
// Kalm frame's masked group (control points 72963: its culling chain 3759/3792/3814, its base pass 11650 and its masked
// prepass 4564, made one fake game by tools/export_survey_reference.py and tools/export_masks_reference.py): the capture
// builds the group, then the check against the frame's own depth (after the prepass, so with the game's foliage cut
// out) runs twice: without the masks (the masked prepass not drawn: every instance forced opaque) and with them. The
// prepass's batch is drawn as two dispatches of half its entries each (FakeGame::SplitBatches), as the game draws a
// group's meshes in several (session 29: a round ran in the first dispatch that drew its group alone); with
// --split-list the second in a list of its own, as the game records a pass in several parallel lists (session 30: a
// round ran in the first list to close alone).
// masked_scene_test <fake game> <depth folder> <View cbuffer> [--gbv] [--split-list] [--image <prefix>]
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
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"

namespace {

using ff7rt::PassKind;

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 4) {
    std::printf(
        "usage: masked_scene_test <fake game> <depth folder> <View cbuffer> [--gbv] [--split-list] "
        "[--image <prefix>]\n");
    return 2;
  }
  bool gbv = false, split_list = false;
  std::string image;
  for (int i = 4; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--split-list") split_list = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image = argv[++i];
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::printf("no device\n");
    return 2;
  }
  ff7rt::test::FakeGame game;
  std::string error;
  if (!game.Build(gpu, argv[1], &error) || !game.SplitBatches(gpu, PassKind::kMasked, 4)) {
    std::printf("fake game: %s\n", error.empty() ? "its masked prepass's batches could not be split" : error.c_str());
    return 2;
  }
  const int kB = static_cast<int>(PassKind::kBase), kMk = static_cast<int>(PassKind::kMasked);
  if (!game.has[kMk]) {
    std::printf("the fake game has no masked prepass\n");
    return 2;
  }
  ff7rt::test::Checks check;
  ff7rt::capture::Manager manager;
  ff7rt::test::FakeFrames frames(gpu, game, manager, check);
  if (!frames.Load(argv[2], argv[3])) {
    std::printf("no depth or View\n");
    return 2;
  }
  ff7rt::capture::Settings settings = ff7rt::test::FakeSettings();
  settings.check_image = true;  // compared sample by sample
  settings.mask_slots = 256;
  if (!manager.Initialize(gpu.device, settings, &error)) {
    std::printf("manager: %s\n", error.c_str());
    return 2;
  }
  const auto save = [&](const ff7rt::capture::CheckResult& c, const char* suffix) {
    if (image.empty() || c.image.empty()) return;
    std::ofstream out(image + suffix, std::ios::binary);
    const uint32_t size[2] = {c.samples_x, c.samples_y};
    out.write(reinterpret_cast<const char*>(size), 8);
    out.write(reinterpret_cast<const char*>(c.image.data()), c.image.size() * 4);
  };

  // The group the base pass draws (element 0) built; the check without masks.
  const uint64_t fp = game.expected[kB].elements.begin()->second.fingerprint;
  frames.RunUntil([&]() { return manager.Ready(fp); }, 300, "the group built");
  const ff7rt::capture::CheckResult opaque = frames.Check("the check without masks");
  save(opaque, "_opaque.bin");

  // The masked prepass drawn: its masks captured and the records written with them; the check again.
  frames.masked = true;
  frames.split_list = split_list;
  frames.RunUntil([&]() { return manager.stats().masks_masked >= 6; }, 100, "the six masks captured");
  for (int i = 0; i < 5; ++i) frames.Run();  // the records written at a close after the round's readback
  const ff7rt::capture::CheckResult masked = frames.Check("the check with masks");
  save(masked, "_masked.bin");
  // Again against the scene the sun's draw builds: its masked instances read the same records and masks, so the
  // same numbers, sample for sample.
  frames.sun_scene = true;
  const ff7rt::capture::CheckResult masked_sun = frames.Check("the check with masks against the sun's scene");
  frames.sun_scene = false;
  check(manager.stats().checks_sun_scene == 1, "the check did not trace the sun's scene");
  check(masked_sun.within == masked.within && masked_sun.farther == masked.farther &&
            masked_sun.nearer == masked.nearer && masked_sun.image == masked.image &&
            frames.scene_instances == masked.instances,
        "the check with masks against the sun's scene (" + std::to_string(frames.scene_instances) +
            " instances) differs");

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
  static constexpr size_t kValues = ff7rt::capture::kCheckImageBytes / 4;  // ours, the game's, what casts (build 40)
  const auto nearer_at = [](const std::vector<float>& image, size_t i) {
    const float ours = image[kValues * i], theirs = image[kValues * i + 1];
    return ours > 0 && theirs > 0 && (ours - theirs) / theirs < -0.01f;
  };
  check(opaque.image.size() == masked.image.size() && !opaque.image.empty(), "no check images");
  for (size_t i = 0; kValues * i + 1 < masked.image.size() && kValues * i + 1 < opaque.image.size(); ++i)
    new_nearer += nearer_at(masked.image, i) && !nearer_at(opaque.image, i);
  check(new_nearer == 0, std::to_string(new_nearer) + " samples nearer with the masks only");
  std::printf("check without masks: %u samples, within 1%% %u, farther %u, nearer %u, no hit %u\n", opaque.samples,
              opaque.within, opaque.farther, opaque.nearer, opaque.game_hit_ours_missed);
  std::printf("check with masks:    %u samples, within 1%% %u, farther %u, nearer %u, no hit %u\n", masked.samples,
              masked.within, masked.farther, masked.nearer, masked.game_hit_ours_missed);
  std::printf("check with masks against the sun's scene: within 1%% %u, farther %u, nearer %u (sample for sample as "
              "against its own: %s)\n",
              masked_sun.within, masked_sun.farther, masked_sun.nearer, masked_sun.image == masked.image ? "yes" : "NO");
  // (Not the frames it took: that moves with when the GPU's readbacks come back.)
  std::printf("masks: %llu rounds (%llu claimed), %llu masked\n", static_cast<unsigned long long>(st.mask_rounds),
              static_cast<unsigned long long>(st.mask_rounds_claimed), static_cast<unsigned long long>(st.masks_masked));

  // Build 3 (8): the group's mesh records pointing out of range (every other one a mask slot past the pool, the others
  // a UV slot past the soup): the check counts those reads and makes none (the device stays), and keeps every
  // candidate, so it sees what the check without masks saw, sample for sample. The records put back, the check with
  // masks again.
  const uint32_t first_record = manager.RecordsOf(fp);
  constexpr uint32_t kSpoiled = 1024;
  const size_t records_end = (size_t{first_record} + kSpoiled) * 8;
  const std::vector<uint8_t> kept_records = gpu.Read(manager.records(), records_end);
  std::vector<uint32_t> spoiled(kSpoiled * 2);
  memcpy(spoiled.data(), kept_records.data() + size_t{first_record} * 8, spoiled.size() * 4);
  for (uint32_t r = 0; r < kSpoiled; ++r) {
    if (r % 2 == 0) {
      spoiled[2 * r + 1] = 0xC0000000u | 0xFFFu;  // masked, 1x1, slot 4095 (the pool has 256)
    } else {
      spoiled[2 * r] = 0xFFFFFF00u;  // its first triangle's UV slot far past the soup
      spoiled[2 * r + 1] = 0xC0000000u;  // masked, 1x1, slot 0
    }
  }
  const auto write_records = [&](const void* data) {
    ID3D12Resource* staging = gpu.Upload(data, size_t{kSpoiled} * 8);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(manager.records(), size_t{first_record} * 8, staging, 0, size_t{kSpoiled} * 8);
    });
    staging->Release();
  };
  write_records(spoiled.data());
  const ff7rt::capture::CheckResult out_of_range = frames.Check("the check with the records out of range");
  write_records(kept_records.data() + size_t{first_record} * 8);
  const ff7rt::capture::CheckResult restored = frames.Check("the check with the records put back");
  check(out_of_range.alpha_out_of_range != 0, "no alpha test read counted out of range");
  check(out_of_range.within == opaque.within && out_of_range.farther == opaque.farther &&
            out_of_range.nearer == opaque.nearer && out_of_range.image == opaque.image,
        "with the records out of range the check is not the check without masks");
  check(restored.within == masked.within && restored.nearer == masked.nearer && restored.image == masked.image &&
            restored.alpha_out_of_range == 0,
        "with the records put back the check is not the check with masks");
  std::printf("records out of range: %u reads counted and none made; the check as without masks (within 1%% %u, "
              "nearer %u, sample for sample: %s); put back, as with masks: %s\n",
              out_of_range.alpha_out_of_range, out_of_range.within, out_of_range.nearer,
              out_of_range.image == opaque.image ? "yes" : "NO", restored.image == masked.image ? "yes" : "NO");

  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
