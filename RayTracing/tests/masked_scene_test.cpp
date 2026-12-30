// Offline test of the masked surfaces end to end (docs/plan.md, stage 0 "Foliage and other masked materials") on the
// Kalm frame's masked group (control points 72963: its culling chain 3759/3792/3814, its base pass 11650 and its masked
// prepass 4564, made one fake game by tools/export_survey_reference.py and tools/export_masks_reference.py): the
// capture builds the group, then the check against the frame's own depth (after the prepass, so with the game's foliage
// cut out) runs twice: without the masks (the masked prepass not drawn: every instance forced opaque) and with them.
// The prepass's batch is drawn as two dispatches of half its entries each (FakeGame::SplitBatches), as the game draws a
// group's meshes in several (session 29: a round ran in the first dispatch that drew its group alone); with
// --split-list the second in a list of its own, as the game records a pass in several parallel lists (session 30: a
// round ran in the first list to close alone).
// masked_scene_test <fake game> <depth folder> <View cbuffer> [--gbv] [--groups] [--materials] [--more <survey>]
// [--split-list] [--image <prefix>]
//   --materials: measure each cutout by temporarily making just that material opaque.
//   --more: include a further chain from the same capture. Repeat to include the whole
//   environment. This keeps a cutout's background in the comparison. Implies --groups.
//   --groups: derive the expected counts from all groups' exported masks.
//   The masks: exactly the materials the batch reads, captured; the mesh records written with them. The check with
//   the masks: the samples where ours is nearer than the game's depth (our solid cards in front of what the game
//   shows through them) fall by at least 60%, every one left was nearer without the masks too (cutting out only
//   removes). Preserve 90% of samples already within 1%. Every new match
//   must have had a false foreground hit before. The original Kalm fixture
//   also checks the total count within 10%. Kalm's depth comes from the game's dithered test
//   (opacity against blue noise; the capture ran without the Vegetation and Hair Fix), ours from a plain one at 0.5,
//   so where the opacity lies between 0 and 1 the two keep different pixels: a speckle of nearer samples stays
//   (2026-11-08: 1,126 nearer without the masks, 306 with them, 0 new; within 1,136 and 1,050).
//   --image <prefix>: both checks' distances as <prefix>_opaque.bin and <prefix>_masked.bin (tools/check_image.py).
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"

namespace {

using ff7rt::PassKind;

// A current prepass can draw several groups and can include solid and
// fully transparent masks. Count those independently from the exported
// bitmaps. The original Kalm fixture still requires all six cutouts.
struct Expected {
  std::map<uint64_t, uint32_t> slots;
  size_t masked = 0, opaque = 0, transparent = 0;

  bool Load(const ff7rt::test::FakeGame& game, const std::filesystem::path& folder) {
    const size_t before = masked + opaque + transparent;
    const auto& elements = game.expected[static_cast<int>(PassKind::kMasked)].elements;
    std::map<uint32_t, uint64_t> owners;
    std::set<std::pair<uint32_t, uint32_t>> claims;
    std::ifstream file(folder / "expected.txt");
    std::string line, tag;
    while (std::getline(file, line)) {
      std::istringstream row(line);
      row >> tag;
      uint32_t slot;
      if (tag == "claim") {
        uint32_t group, material;
        if (!(row >> group >> material >> slot) || !elements.count(group) || !claims.emplace(group, material).second ||
            !owners.emplace(slot, elements.at(group).fingerprint).second)
          return false;
      } else if (tag == "mask") {
        uint32_t w, h;
        if (!(row >> slot >> w >> h) || !owners.count(slot) || !w || !h || w > 512 || h > 512) return false;
        const uint64_t group = owners.at(slot);
        owners.erase(slot);
        const auto bits = ff7rt::test::ReadArray<uint32_t>(folder / ("mask_" + std::to_string(slot) + ".bin"));
        if (bits.size() != (w * h + 31) / 32) return false;
        uint32_t covered = 0;
        for (uint32_t i = 0; i < w * h; ++i) covered += (bits[i / 32] >> (i % 32)) & 1;
        auto& held = slots[group];
        if (covered == 0) ++transparent;
        else if (covered == w * h) ++opaque;
        else {
          ++masked;
          ++held;
        }
      }
    }
    return file.eof() && owners.empty() && !claims.empty() && before + claims.size() == masked + opaque + transparent;
  }
};

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 4) {
    std::printf(
        "usage: masked_scene_test <fake game> <depth folder> <View cbuffer> [--gbv] [--groups] [--materials] [--more "
        "<survey>] [--split-list] "
        "[--image <prefix>]\n");
    return 2;
  }
  bool gbv = false, split_list = false, groups = false, materials = false;
  std::string image;
  std::vector<std::string> more;
  for (int i = 4; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--groups") groups = true;
    if (std::string(argv[i]) == "--materials") materials = true;
    if (std::string(argv[i]) == "--more") {
      if (i + 1 == argc) return 2;
      more.emplace_back(argv[++i]);
      groups = true;
    }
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
  Expected expected;
  if (!game.has[kB] || game.expected[kB].elements.empty()) return 2;
  if (groups) {
    if (!expected.Load(game, std::filesystem::path(argv[1]) / "masked")) {
      std::printf("Need the complete exported mask reference.\n");
      return 2;
    }
  } else {
    expected.slots.emplace(game.expected[kB].elements.begin()->second.fingerprint, 6);
    expected.masked = 6;
  }
  std::vector<std::unique_ptr<ff7rt::test::FakeGame>> chains;
  std::set<uint64_t> visible;
  if (!more.empty()) {
    for (const auto& [_, g] : game.expected[kB].elements) visible.insert(g.fingerprint);
    for (const std::string& path : more) {
      auto& other = chains.emplace_back(std::make_unique<ff7rt::test::FakeGame>());
      if (!other->Build(gpu, path, &error) ||
          (other->has[kMk] && !expected.Load(*other, std::filesystem::path(path) / "masked"))) {
        std::printf("Invalid chain %s: %s\n", path.c_str(), error.c_str());
        return 2;
      }
      for (const auto& [_, g] : other->expected[kB].elements) visible.insert(g.fingerprint);
    }
    std::printf("%zu visible groups over %zu chains\n", visible.size(), more.size() + 1);
  }
  if (expected.masked == 0) return 2;
  ff7rt::test::Checks check;
  ff7rt::capture::Manager manager;
  ff7rt::test::FakeFrames frames(gpu, game, manager, check);
  for (const auto& other : chains) frames.more_games.push_back(other.get());
  if (!frames.Load(argv[2], argv[3])) {
    std::printf("no depth or View\n");
    return 2;
  }
  ff7rt::capture::Settings settings = ff7rt::test::FakeSettings();
  settings.check_image = true;  // compared sample by sample
  settings.mask_slots = 256;
  if (!more.empty()) {
    settings.copies_mb = settings.work_mb = 128;
    settings.soup_mb = 512;
    settings.blas_mb = 1024;
  }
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

  const auto ready = [&]() {
    for (uint64_t fp : visible)
      if (!manager.Ready(fp)) return false;
    for (const auto& pair : expected.slots)
      if (!manager.Ready(pair.first)) return false;
    return true;
  };
  frames.RunUntil(ready, more.empty() ? 300 : 900, "all masked groups built");
  if (!ready()) {
    for (uint64_t fp : visible)
      if (!manager.Ready(fp)) std::printf("Not ready: %016llx\n", static_cast<unsigned long long>(fp));
    return 1;
  }
  const ff7rt::capture::CheckResult opaque = frames.Check("the check without masks");
  save(opaque, "_opaque.bin");

  // The masked prepass drawn: its masks captured and the records written with them; the check again.
  frames.masked = true;
  frames.split_list = split_list;
  frames.RunUntil(
      [&]() {
        const auto s = manager.stats();
        return s.masks_masked >= expected.masked && s.masks_opaque >= expected.opaque &&
               s.masks_transparent >= expected.transparent;
      },
      more.empty() ? 100 : 300, "all masks captured");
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
  std::map<uint32_t, uint32_t> ranges;
  size_t records_end = 0;
  for (const auto& [fp, count] : expected.slots) {
    uint32_t table = 0;
    std::vector<uint32_t> slots;
    check(manager.MasksOf(fp, &table, &slots) && slots.size() == count,
          "group holds " + std::to_string(slots.size()) + " masks, expected " + std::to_string(count));
    ff7rt::capture::Manager::CutView cut;
    const uint32_t start = manager.RecordsOf(fp);
    if (!manager.CutOf(fp, &cut) || !cut.mesh_count || start == 0xFFFFFFFFu ||
        (size_t{start} + cut.mesh_count) * 8 > manager.records()->GetDesc().Width) {
      std::printf("Missing or invalid mesh records.\n");
      return 1;
    }
    ranges.emplace(start, cut.mesh_count);
    records_end = std::max(records_end, (size_t{start} + cut.mesh_count) * 8);
  }
  check(st.masks_masked == expected.masked && st.masks_opaque == expected.opaque &&
            st.masks_transparent == expected.transparent,
        "masks captured: " + std::to_string(st.masks_masked) + " masked, " + std::to_string(st.masks_opaque) +
            " opaque, " + std::to_string(st.masks_transparent) + " transparent");
  std::printf("mask pool: %llu short rounds, %llu with no room\n",
              static_cast<unsigned long long>(st.mask_rounds_partial),
              static_cast<unsigned long long>(st.masks_no_room));
  check(opaque.nearer > 0 && opaque.within > 0, "no visible cutout in this fixture");
  check(masked.nearer * 10 <= opaque.nearer * 4, "ours nearer: " + std::to_string(masked.nearer) + " with the masks, " +
                                                     std::to_string(opaque.nearer) + " without");
  if (!groups)
    check(masked.within * 10 >= opaque.within * 9 && masked.within * 10 <= opaque.within * 11,
          "within 1%: " + std::to_string(masked.within) + " with the masks, " + std::to_string(opaque.within) +
              " without");
  // Per sample: a nearer one with the masks was nearer without them.
  uint32_t new_nearer = 0, gained = 0, lost = 0, unexplained = 0;
  static constexpr size_t kValues = ff7rt::capture::kCheckImageBytes / 4;  // ours, the game's, what casts (build 40)
  const auto nearer_at = [](const std::vector<float>& image, size_t i) {
    const float ours = image[kValues * i], theirs = image[kValues * i + 1];
    return ours > 0 && theirs > 0 && (ours - theirs) / theirs < -0.01f;
  };
  const auto match_at = [](const std::vector<float>& image, size_t i) {
    const float ours = image[kValues * i], theirs = image[kValues * i + 1];
    return ours > 0 && theirs > 0 && std::abs((ours - theirs) / theirs) <= .01f;
  };
  check(opaque.image.size() == masked.image.size() && !opaque.image.empty(), "no check images");
  for (size_t i = 0; kValues * i + 1 < masked.image.size() && kValues * i + 1 < opaque.image.size(); ++i) {
    const bool had = match_at(opaque.image, i), has = match_at(masked.image, i);
    lost += had && !has;
    gained += has && !had;
    unexplained += has && !had && !nearer_at(opaque.image, i);
    new_nearer += nearer_at(masked.image, i) && !nearer_at(opaque.image, i);
  }
  std::printf("depth matches: %u revealed, %u lost, %u gains without a foreground hit\n", gained, lost, unexplained);
  check(masked.within + lost == opaque.within + gained && lost * 10 <= opaque.within && !unexplained,
        "depth matches lost or gained without a cutout in front");
  check(new_nearer == 0, std::to_string(new_nearer) + " samples nearer with the masks only");
  std::printf("check without masks: %u samples, within 1%% %u, farther %u, nearer %u, no hit %u\n", opaque.samples,
              opaque.within, opaque.farther, opaque.nearer, opaque.game_hit_ours_missed);
  std::printf("check with masks:    %u samples, within 1%% %u, farther %u, nearer %u, no hit %u\n", masked.samples,
              masked.within, masked.farther, masked.nearer, masked.game_hit_ours_missed);
  std::printf(
      "check with masks against the sun's scene: within 1%% %u, farther %u, nearer %u (sample for sample as "
      "against its own: %s)\n",
      masked_sun.within, masked_sun.farther, masked_sun.nearer, masked_sun.image == masked.image ? "yes" : "NO");
  // (Not the frames it took: that moves with when the GPU's readbacks come back.)
  std::printf("masks: %llu rounds (%llu claimed), %llu masked\n", static_cast<unsigned long long>(st.mask_rounds),
              static_cast<unsigned long long>(st.mask_rounds_claimed),
              static_cast<unsigned long long>(st.masks_masked));

  // Build 3 (8): the group's mesh records pointing out of range (every other one a mask slot past the pool, the others
  // a UV slot past the soup): the check counts those reads and makes none (the device stays), and keeps every
  // candidate, so it sees what the check without masks saw, sample for sample. The records put back, the check with
  // masks again.
  const auto kept_records = gpu.Read(manager.records(), records_end);
  if (kept_records.size() != records_end) return 1;
  std::vector<uint32_t> spoiled(records_end / 4);
  memcpy(spoiled.data(), kept_records.data(), records_end);
  for (const auto& [first, count] : ranges) {
    for (uint32_t r = first; r < first + count; ++r) {
      if (r % 2 == 0) {
        spoiled[2 * r + 1] = 0xC0000000u | 0xFFFu;  // slot past the pool
      } else {
        spoiled[2 * r] = 0xFFFFFF00u;  // UV past the soup
        spoiled[2 * r + 1] = 0xC0000000u;
      }
    }
  }
  const auto write_records = [&](const void* data) {
    ID3D12Resource* staging = gpu.Upload(data, records_end);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(manager.records(), 0, staging, 0, records_end);
    });
    staging->Release();
  };
  if (materials) {
    for (const auto& [fp, count] : expected.slots) {
      if (!count) continue;
      uint32_t table;
      std::vector<uint32_t> slots;
      if (!manager.MasksOf(fp, &table, &slots)) return 1;
      constexpr uint32_t kMaterials = 4096;
      const auto entries = gpu.Read(manager.work_buffer(), kMaterials * 4, table);
      const uint32_t start = manager.RecordsOf(fp);
      if (!ranges.count(start)) return 1;
      for (uint32_t material = 0; material < kMaterials; ++material) {
        uint32_t mark;
        memcpy(&mark, entries.data() + material * 4, 4);
        if ((mark >> 30) != 3) continue;
        std::vector<uint32_t> records(records_end / 4);
        memcpy(records.data(), kept_records.data(), records_end);
        uint32_t meshes = 0;
        for (uint32_t j = start; j < start + ranges.at(start); ++j) {
          if (records[2 * j + 1] != mark) continue;
          records[2 * j + 1] = 0;
          ++meshes;
        }
        if (!meshes) continue;
        write_records(records.data());
        const auto disabled = frames.Check("one cutout opaque");
        if (disabled.image.size() != masked.image.size()) return 1;
        uint32_t changed = 0, added = 0, removed = 0;
        for (size_t j = 0; kValues * j + 1 < disabled.image.size(); ++j) {
          changed += disabled.image[kValues * j] != masked.image[kValues * j];
          added += !match_at(disabled.image, j) && match_at(masked.image, j);
          removed += match_at(disabled.image, j) && !match_at(masked.image, j);
        }
        std::printf(
            "Cutout %016llx material %u (%u meshes): %u changed, %u revealed, %u lost, %d false foreground removed\n",
            static_cast<unsigned long long>(fp), material, meshes, changed, added, removed,
            static_cast<int>(disabled.nearer) - static_cast<int>(masked.nearer));
      }
    }
    write_records(kept_records.data());
  }
  write_records(spoiled.data());
  const ff7rt::capture::CheckResult out_of_range = frames.Check("the check with the records out of range");
  write_records(kept_records.data());
  const ff7rt::capture::CheckResult restored = frames.Check("the check with the records put back");
  // What the rays met is told by the records themselves, so only the distances are those without masks.
  bool as_opaque = out_of_range.image.size() == opaque.image.size();
  for (size_t i = 0; as_opaque && i < opaque.image.size(); ++i)
    as_opaque = i % kValues == kValues - 1 || out_of_range.image[i] == opaque.image[i];
  check(out_of_range.alpha_out_of_range != 0, "no alpha test read counted out of range");
  check(out_of_range.within == opaque.within && out_of_range.farther == opaque.farther &&
            out_of_range.nearer == opaque.nearer && as_opaque,
        "with the records out of range the check is not the check without masks");
  check(restored.within == masked.within && restored.nearer == masked.nearer && restored.image == masked.image &&
            restored.alpha_out_of_range == 0,
        "with the records put back the check is not the check with masks");
  std::printf(
      "records out of range: %u reads counted and none made; the check as without masks (within 1%% %u, "
      "nearer %u, sample for sample: %s); put back, as with masks: %s\n",
      out_of_range.alpha_out_of_range, out_of_range.within, out_of_range.nearer, as_opaque ? "yes" : "NO",
      restored.image == masked.image ? "yes" : "NO");

  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
