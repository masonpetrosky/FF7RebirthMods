// Offline test of the materials at hit points (docs/plan.md, "Stage 4") on the Kalm frame: the capture builds Kalm's
// groups 12-13 and its characters and props (tests/kalm_scene.hpp, as for the sun and AO tests) and, at the base pass,
// captures the albedo of the materials its batch draws (the fake game's "albedo" folder,
// tools/export_albedo_reference.py: 18 materials), the batch drawn as two dispatches (FakeGame::SplitBatches: the
// first an eighth of its entries, the second the rest, which draws some materials alone) in two lists, as the game
// draws a group's meshes in several dispatches of several parallel lists (session 29: a round ran in the first
// dispatch that drew its group alone; session 30: in the first list to close alone; both times the others'
// materials were never captured). Checked:
//  - every material the batch draws has its record (a tile, or none for a material without a base colour), and no
//    other material has one;
//  - each tile against its source: per texel the game's base colour texture and metallic texture decoded on the CPU by
//    the formats' specifications at the mip and the texel the copy reads (game_survey.hlsl, CopyAlbedo): its mean
//    within 1/255 a channel of the source's, every texel within 1/255 of that decode or of NVIDIA's (whose GPUs
//    interpolate BC1 colours and BC4 metallic with integer weights, see tests/textures.hpp).
//  - primary rays from the camera (tests/albedo_probe.hlsl) through every pixel's surface point: on environment pixels
//    (the hit an environment instance within 10 cm of the depth's surface), our albedo at the hit
//    (src/lighting/albedo.hlsli) against the G-buffer's (C's colour, sRGB, x (1 - B's metallic), both linear), the
//    largest of the three channels' differences: median at most 0.02, 90th percentile at most 0.08 (a 64-texel tile
//    against the full texture's detail); and below the same numbers for each material's mean colour in place of its
//    texels (so the UVs pick the right texels);
//  - coverage: at least 99% of those environment hits have their material's tile;
//  - the pool over later rounds: its tiles in use stay the groups' own.
// Then the characters' and props' sections (docs/plan.md, "Design: the characters and props"):
//  - 256 frames' sampling at the sun's draw (section_albedo.hlsl's compute form, at the cell each frame's scene gives:
//    every cell once): each section's average against the CPU's blend of the same samples (the same sample counts,
//    within 1e-5; the CPU takes G-buffer C's colours as the GPU decodes them, tests/srgb_table.hlsl) and against the
//    plain mean of the G-buffer's albedo over its pixels (within 0.01, sections with at least 16 samples); the
//    per-pixel spread reported;
//  - primary rays on the characters' and props' pixels: their sections' averages against the G-buffer's, nearer than
//    the neutral grey (median and 90th percentile);
//  - after withholding every tile for a cut, the first bounce can already use the wall's own colour on at least
//    95% of the environment pixels, and the median error improves on neutral grey;
//  - the AO pass in game form at its stand-in draw (tests/pixel_pass.hpp) samples exactly what the compute form does;
//  - sections dropped give their slots back, and slots taken again start cleared.
// albedo_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw> <G-buffer B raw>
//             <G-buffer C raw> [--gbv] [--image <file>] [--more <survey>]...
//   The raws are tools/rdc_textures.py's mip 0 of G-buffer A (R10G10B10A2), B and C (B8G8R8A8) at the sun's draw
//   14481.
//   --image: per pixel of the view rect ours and the G-buffer's albedo (linear float3 each) and the probe's code
//   (uint32, tests/albedo_probe.hlsl), after uint32 width and height.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "capture/survey.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kAlbedoProbe.h"
#include "kSectionFinalize.h"
#include "kSectionSample.h"
#include "kSrgbTable.h"
#include "kalm_scene.hpp"
#include "pixel_pass.hpp"
#include "textures.hpp"

namespace {

using ff7rt::PassKind;
using ff7rt::test::CheckPixelPass;
using ff7rt::test::PassTexture;
using ff7rt::test::PixelPassResult;

// tests/albedo_probe.hlsl's codes.
constexpr uint32_t kProbeNone = 0, kProbeNeutral = 1, kProbeTile = 2, kProbeSection = 0x40000000u;
constexpr uint32_t kSampleGrid = ff7rt::survey::kSectionGrid;
// The first of the base pass's two dispatches draws this share of the batch, the second the rest.
constexpr double kFirstShare = 0.125;

// A material the base pass's batch draws (expected.txt): its group element, its index, its textures' resource ids
// (-1: none) and the meshlets that draw it.
struct DrawnMaterial {
  uint32_t element = 0, material = 0;
  int64_t base = -1, metallic = -1;
  uint32_t meshlets = 0;
};

// A texture tools/rdc_textures.py saved: its size, mips and their blocks.
struct SavedTexture {
  uint32_t width = 0, height = 0;
  std::string format;
  std::vector<std::vector<uint8_t>> mips;
};

bool LoadTexture(const std::filesystem::path& dir, int64_t rid, SavedTexture* t) {
  const std::string name = "tex" + std::to_string(rid);
  const std::vector<uint8_t> info = ff7rt::test::ReadFile(dir / (name + ".json"));
  const std::string json(info.begin(), info.end());
  t->width = ff7rt::test::JsonNumber(json, "width");
  t->height = ff7rt::test::JsonNumber(json, "height");
  t->format = ff7rt::test::JsonText(json, "format");
  const uint32_t mips = ff7rt::test::JsonNumber(json, "mips");
  for (uint32_t m = 0; m < mips; ++m)
    t->mips.push_back(ff7rt::test::ReadFile(dir / (name + "_mip" + std::to_string(m) + ".bin")));
  return t->width != 0 && t->height != 0 && !t->mips.empty();
}

// The mip the copy reads (game_survey.hlsl, TileLevel: the first no larger than a tile's side) and its size.
uint32_t TileLevel(const SavedTexture& t, uint32_t* width, uint32_t* height) {
  uint32_t mip = 0;
  while (mip + 1 < t.mips.size() && std::max(t.width >> mip, t.height >> mip) > ff7rt::survey::kAlbedoSide) ++mip;
  *width = std::max(t.width >> mip, 1u);
  *height = std::max(t.height >> mip, 1u);
  return mip;
}

float FromSrgb(float c) {
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float Quantile(std::vector<float> v, float q) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(q * (v.size() - 1) + 0.5f));
  std::nth_element(v.begin(), v.begin() + k, v.end());
  return v[k];
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 8) {
    std::printf(
        "usage: albedo_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
        "<G-buffer A raw> <G-buffer B raw> <G-buffer C raw> [--gbv] [--image <file>] [--more <survey>]...\n");
    return 2;
  }
  ff7rt::test::KalmScene kalm;
  bool gbv = false;
  std::string image;
  for (int i = 8; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image = argv[++i];
    if (std::string(argv[i]) == "--more" && i + 1 < argc) kalm.more_surveys.emplace_back(argv[++i]);
  }
  kalm.split_captures = true;
  kalm.split_share = kFirstShare;
  kalm.split_lists = true;
  std::string error;
  if (!kalm.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = kalm.gpu;
  ff7rt::test::FakeGame& game = kalm.game;
  ff7rt::test::Checks& check = kalm.check;
  ff7rt::capture::Manager& manager = kalm.manager;
  ff7rt::test::FakeFrames& frames = kalm.frames();
  const uint32_t width = kalm.width, height = kalm.height;
  const int kA = static_cast<int>(PassKind::kAlbedo);
  if (!game.has[kA]) {
    std::printf("the fake game has no albedo capture (its \"albedo\" folder)\n");
    return 2;
  }
  // The materials the batch draws and where their textures are.
  const std::filesystem::path albedo_dir = std::filesystem::path(argv[1]) / "albedo";
  std::vector<DrawnMaterial> drawn;
  std::map<int64_t, std::filesystem::path> texture_dirs;
  std::map<uint32_t, ff7rt::test::FakeExpectedElement> elements;
  std::set<uint64_t> groups;
  // A partial scene can put the wall's tile on the woodwork in front of it.
  // Read each recorded batch in its own element space. The RenderDoc
  // resource IDs, on the other hand, are unique throughout the frame.
  const auto include_batch = [&](const ff7rt::test::FakeGame& batch, const std::filesystem::path& dir, uint32_t at) {
    if (!batch.has[kA]) return;
    for (const auto& [e, entry] : batch.expected[kA].elements) {
      check(groups.insert(entry.fingerprint).second, "overlapping batches in albedo reference");
      elements[at + e] = entry;
    }
    for (const ff7rt::test::FakeTexture& t : batch.textures[kA]) texture_dirs[t.id] = t.dir;
    std::ifstream file(dir / "expected.txt");
    std::string line, word;
    while (std::getline(file, line)) {
      std::istringstream in(line);
      DrawnMaterial m;
      if (in >> word && word == "material" && in >> m.element >> m.material >> m.base >> m.metallic >> m.meshlets) {
        m.element += at;
        drawn.push_back(m);
      }
    }
  };
  include_batch(game, albedo_dir, 0);
  for (uint32_t i = 0; i < kalm.more_games.size(); ++i)
    include_batch(*kalm.more_games[i], std::filesystem::path(kalm.more_surveys[i]) / "albedo",
                  (i + 1) * ff7rt::survey::kElements);
  if (drawn.empty()) {
    std::printf("no drawn materials in %s\n", (albedo_dir / "expected.txt").string().c_str());
    return 2;
  }
  // The two dispatches' materials: some must be drawn by the second alone, or the split tests nothing.
  {
    const ff7rt::test::FakeView* entries = game.View(PassKind::kAlbedo, 0, 0);
    const ff7rt::test::FakeView* offsets = game.View(PassKind::kAlbedo, 1, 0);
    const ff7rt::test::FakeView* counts = game.View(PassKind::kAlbedo, 2, 0);
    const std::vector<uint8_t> globals = ff7rt::test::ReadFile(albedo_dir / "globals.bin");
    uint32_t environment_counts[2] = {};  // $Globals MassiveEnvironmentCounts: the first group's number, the batch
    if (globals.size() >= 408) memcpy(environment_counts, globals.data() + 400, 8);
    const uint32_t b = environment_counts[1];
    std::set<std::pair<uint32_t, uint32_t>> first_part, second_part;  // (element, material)
    if (entries != nullptr && offsets != nullptr && counts != nullptr && b < offsets->count && b < counts->count) {
      uint32_t first = 0, count = 0;
      memcpy(&first, game.ViewBytes(*offsets) + size_t{b} * 4, 4);
      memcpy(&count, game.ViewBytes(*counts) + size_t{b} * 4, 4);
      const uint32_t share = static_cast<uint32_t>(count * kFirstShare);
      for (uint32_t i = 0; i < count && size_t{first} + i < entries->count; ++i) {
        uint32_t entry[2];
        memcpy(entry, game.ViewBytes(*entries) + (size_t{first} + i) * 8, 8);
        const std::pair<uint32_t, uint32_t> key = {(entry[0] >> 24) - environment_counts[0], entry[1] >> 20};
        (i < share ? first_part : second_part).insert(key);
      }
    }
    size_t second_alone = 0;
    for (const auto& key : second_part) second_alone += first_part.count(key) == 0;
    std::printf(
        "the base pass as two dispatches in two lists: the first draws %zu of the materials, the second %zu, %zu of "
        "them "
        "the second alone\n",
        first_part.size(), second_part.size(), second_alone);
    check(second_alone != 0, "the second dispatch draws no material of its own: the split tests nothing");
  }

  const std::vector<uint8_t> gbuffer_a = ff7rt::test::ReadFile(argv[5]), gbuffer_b = ff7rt::test::ReadFile(argv[6]),
                             gbuffer_c = ff7rt::test::ReadFile(argv[7]);
  const size_t texels = size_t{width} * height * 4;
  if (gbuffer_a.size() < texels || gbuffer_b.size() < texels || gbuffer_c.size() < texels) {
    std::printf("missing inputs\n");
    return 2;
  }
  frames.RunUntil([&]() { return manager.stats().albedo_tiles + manager.stats().albedo_none >= drawn.size(); },
                  kalm.more_games.empty() ? 100 : 400, "the materials' albedo captured");
  for (int i = 0; i < 5; ++i) frames.Run();  // the records written at a close after the round's readback
  // A check with the characters and props: the rays use its TLAS (environment first, then the draws).
  kalm.CheckWithDraws(4, false);
  const ff7rt::capture::CheckResult traced =
      frames.checks.empty() ? ff7rt::capture::CheckResult{} : frames.checks.back();
  const ff7rt::capture::Manager::Stats st = manager.stats();
  // (Not the frames it took: that moves with when the GPU's readbacks come back.)
  std::printf("albedo: %llu rounds (%llu claimed), %llu tiles, %llu without a base colour, %llu without room\n",
              static_cast<unsigned long long>(st.albedo_rounds),
              static_cast<unsigned long long>(st.albedo_rounds_claimed),
              static_cast<unsigned long long>(st.albedo_tiles), static_cast<unsigned long long>(st.albedo_none),
              static_cast<unsigned long long>(st.albedo_no_room));

  // The records: each drawn material's, and none for the others.
  const std::vector<uint8_t> work = gpu.Read(manager.work_buffer(), manager.work_buffer()->GetDesc().Width);
  const std::vector<uint8_t> pool = gpu.Read(manager.albedo(), manager.albedo()->GetDesc().Width);
  std::map<uint32_t, uint32_t> table_of;  // element -> the table's offset in the work buffer
  for (const auto& [e, x] : elements) {
    uint32_t table = 0;
    std::vector<uint32_t> tiles;
    if (manager.AlbedoOf(x.fingerprint, &table, &tiles)) table_of[e] = table;
    check(table_of.count(e) != 0, "element " + std::to_string(e) + " has no albedo table");
  }
  const auto record_of = [&](uint32_t element, uint32_t material) {
    const auto it = table_of.find(element);
    uint32_t record = 0;
    if (it != table_of.end() && material < ff7rt::survey::kAlbedoMaterials &&
        size_t{it->second} + (size_t{material} + 1) * 4 <= work.size())
      memcpy(&record, work.data() + it->second + size_t{material} * 4, 4);
    return record;
  };
  uint32_t recorded = 0;
  for (const auto& [e, table] : table_of)
    for (uint32_t m = 0; m < ff7rt::survey::kAlbedoMaterials; ++m) recorded += record_of(e, m) != 0;
  check(recorded == drawn.size(),
        std::to_string(recorded) + " materials have a record, not the " + std::to_string(drawn.size()) + " drawn");

  // Each tile against its source, texel by texel at the copy's mip and texels.
  constexpr uint32_t kSide = ff7rt::survey::kAlbedoSide;
  std::map<uint32_t, float> tile_mean_linear[3];  // tile -> its mean albedo (linear, base x (1 - metallic))
  uint32_t tiles_checked = 0, placeholders = 0;
  uint64_t texels_spec = 0, texels_nvidia = 0;
  float worst_mean = 0, worst_texel = 0;
  for (const DrawnMaterial& m : drawn) {
    const uint32_t record = record_of(m.element, m.material);
    const std::string what = "material " + std::to_string(m.element) + "/" + std::to_string(m.material);
    if (m.base < 0) {
      check(record == ff7rt::survey::kAlbedoNone, what + " without a base colour: record " + std::to_string(record));
      continue;
    }
    SavedTexture base, metallic;
    const DXGI_FORMAT base_format = LoadTexture(texture_dirs[m.base], m.base, &base)
                                        ? ff7rt::test::GameTextureFormat(base.format)
                                        : DXGI_FORMAT_UNKNOWN;
    if ((base_format != DXGI_FORMAT_BC1_UNORM_SRGB && base_format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ||
        (m.metallic >= 0 &&
         (!LoadTexture(texture_dirs[m.metallic], m.metallic, &metallic) || metallic.format.rfind("BC4", 0) != 0))) {
      check(false, what + ": its textures not loaded as sRGB base colour and BC4 metallic");
      continue;
    }
    uint32_t bw, bh, mw = 1, mh = 1;
    const uint32_t bm = TileLevel(base, &bw, &bh), mm = m.metallic >= 0 ? TileLevel(metallic, &mw, &mh) : 0;
    // The street uses a one-pixel white texture with no metal on meshes
    // tinted in the material. Copying white would be a false match.
    bool white = base_format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && bw == 1 && bh == 1 && base.mips[bm].size() == 4 &&
                 base.mips[bm][0] == 255 && base.mips[bm][1] == 255 && base.mips[bm][2] == 255;
    if (white && m.metallic >= 0) {
      white = metallic.mips[mm].size() == size_t{(mw + 3) / 4} * ((mh + 3) / 4) * 8;
      for (uint32_t y = 0; y < mh && white; ++y)
        for (uint32_t x = 0; x < mw && white; ++x) white = ff7rt::test::Bc4Texel(metallic.mips[mm], mw, x, y) == 0;
    }
    if (white) {
      check(record == ff7rt::survey::kAlbedoNone, what + " kept its white placeholder");
      ++placeholders;
      continue;
    }
    const uint32_t tile = record & 0x3FFFFFFFu;
    if ((record >> 30) != 3 || tile >= manager.albedo_tiles() ||
        (size_t{tile} + 1) * ff7rt::survey::kAlbedoTileBytes > pool.size()) {
      check(false, what + " has no tile: record " + std::to_string(record));
      continue;
    }
    // Per texel: the copy's word against both decodes of the source texel it reads (BC1 colour and BC4 metallic).
    double ours_sum[4] = {}, spec_sum[4] = {}, linear_sum[3] = {};
    float texel_max = 0;
    uint32_t worst = 0, worst_word = 0, as_spec = 0, as_nvidia = 0;
    float worst_spec[4] = {}, worst_nvidia[4] = {};
    for (uint32_t t = 0; t < kSide * kSide; ++t) {
      const float u = (t % kSide + 0.5f) / kSide, v = (t / kSide + 0.5f) / kSide;
      const uint32_t bx = std::min(static_cast<uint32_t>(u * bw), bw - 1),
                     by = std::min(static_cast<uint32_t>(v * bh), bh - 1);
      float spec[4], nvidia[4];
      if (base_format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        const size_t at = (size_t{by} * bw + bx) * 4;
        if (at + 4 > base.mips[bm].size()) {
          check(false, what + ": truncated BGRA base colour");
          break;
        }
        for (int k = 0; k < 3; ++k) spec[k] = nvidia[k] = base.mips[bm][at + 2 - k];
      } else {
        ff7rt::test::Bc1Texel(base.mips[bm], bw, bx, by, spec);
        ff7rt::test::Bc1Texel(base.mips[bm], bw, bx, by, nvidia, ff7rt::test::Bc1Decoder::kNvidia);
      }
      const uint32_t mx = std::min(static_cast<uint32_t>(u * mw), mw - 1),
                     my = std::min(static_cast<uint32_t>(v * mh), mh - 1);
      spec[3] = m.metallic < 0 ? 0 : 255 * ff7rt::test::Bc4Texel(metallic.mips[mm], mw, mx, my);
      nvidia[3] = m.metallic < 0
                      ? 0
                      : 255 * ff7rt::test::Bc4Texel(metallic.mips[mm], mw, mx, my, ff7rt::test::Bc4Decoder::kNvidia);
      uint32_t word = 0;
      memcpy(&word, pool.data() + size_t{tile} * ff7rt::survey::kAlbedoTileBytes + size_t{t} * 4, 4);
      float off_spec = 0, off_nvidia = 0;
      for (int k = 0; k < 4; ++k) {
        const float ours = static_cast<float>((word >> (8 * k)) & 255u);
        ours_sum[k] += ours;
        spec_sum[k] += spec[k];
        off_spec = std::max(off_spec, std::fabs(ours - spec[k]));
        off_nvidia = std::max(off_nvidia, std::fabs(ours - nvidia[k]));
      }
      for (int k = 0; k < 3; ++k)
        linear_sum[k] += FromSrgb(((word >> (8 * k)) & 255u) / 255.0f) * (1 - (word >> 24) / 255.0f);
      as_spec += off_spec <= 1;
      as_nvidia += off_nvidia <= 1;
      const float off = std::min(off_spec, off_nvidia);
      if (off > texel_max) {
        texel_max = off;
        worst = by * bw + bx;
        worst_word = word;
        memcpy(worst_spec, spec, sizeof(spec));
        memcpy(worst_nvidia, nvidia, sizeof(nvidia));
      }
    }
    float mean_max = 0;
    for (int k = 0; k < 4; ++k)
      mean_max = std::max(mean_max, static_cast<float>(std::fabs(ours_sum[k] - spec_sum[k]) / (kSide * kSide)));
    for (int k = 0; k < 3; ++k) tile_mean_linear[k][tile] = static_cast<float>(linear_sum[k] / (kSide * kSide));
    ++tiles_checked;
    worst_mean = std::max(worst_mean, mean_max);
    worst_texel = std::max(worst_texel, texel_max);
    texels_spec += as_spec;
    texels_nvidia += as_nvidia;
    check(mean_max <= 1.0f, what + ": tile mean off its source by " + std::to_string(mean_max) + " (of 255)");
    check(texel_max <= 1.0f,
          what + ": a tile texel off both decodes of its source by " + std::to_string(texel_max) + " (of 255)");
    // (Not its tile: the claims take tiles in whatever order the GPU's atomics give.)
    std::printf(
        "  %s (%u meshlets): base %lld (%ux%u at mip %u of %ux%u), metallic %lld: mean off by "
        "%.2f; texels within 1 of the specification's decode %u, of NVIDIA's %u (of %u)\n",
        what.c_str(), m.meshlets, static_cast<long long>(m.base), bw, bh, bm, base.width, base.height,
        static_cast<long long>(m.metallic), mean_max, as_spec, as_nvidia, kSide * kSide);
    if (texel_max > 1) {
      const uint32_t x = worst % bw, y = worst / bw;
      std::printf(
          "    the worst, off by %.2f, at mip texel (%u, %u): ours %u %u %u %u, the specification's %.2f %.2f "
          "%.2f %.2f, NVIDIA's %.0f %.0f %.0f %.2f\n",
          texel_max, x, y, worst_word & 255u, (worst_word >> 8) & 255u, (worst_word >> 16) & 255u, worst_word >> 24,
          worst_spec[0], worst_spec[1], worst_spec[2], worst_spec[3], worst_nvidia[0], worst_nvidia[1], worst_nvidia[2],
          worst_nvidia[3]);
    }
  }
  std::printf(
      "tiles against their sources: %u checked; means off by at most %.2f; texels off both decodes by at "
      "most %.0f; within 1 of the specification's %llu, of NVIDIA's %llu (of %u)\n",
      tiles_checked, worst_mean, worst_texel, static_cast<unsigned long long>(texels_spec),
      static_cast<unsigned long long>(texels_nvidia), tiles_checked * kSide * kSide);

  // Primary rays from the camera (tests/albedo_probe.hlsl) through the last check's TLAS (run right after a check,
  // while its characters' BLASes are in their quarantine): per pixel of the view rect our albedo (float3) and its
  // code.
  D3D12_DESCRIPTOR_RANGE1 range = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&range)};
  for (UINT i = 3; i <= 9; ++i) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(ff7rt::compute::RootConstants(0, 99, 7));
  ID3D12RootSignature* root = ff7rt::compute::MakeRootSignature(gpu.device, params, "albedo probe", &error);
  ID3D12PipelineState* pso =
      root == nullptr
          ? nullptr
          : ff7rt::compute::MakePipeline(gpu.device, root, kAlbedoProbe, sizeof(kAlbedoProbe), "albedo probe", &error);
  if (pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                   0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  gpu.device->CreateShaderResourceView(frames.depth, nullptr, heap->GetCPUDescriptorHandleForHeapStart());
  ID3D12Resource* out = gpu.Uav(size_t{width} * height * 16);
  // The probe against `tlas` with `depth` the scene depth's descriptor in the bound heap.
  const auto record_probe = [&](ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE depth,
                                D3D12_GPU_VIRTUAL_ADDRESS tlas, uint32_t environment_instances) {
    list->SetComputeRootSignature(root);
    list->SetPipelineState(pso);
    list->SetComputeRootDescriptorTable(0, depth);
    list->SetComputeRootShaderResourceView(1, tlas);
    list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(5, manager.albedo_records()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(6, manager.albedo()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(7, manager.section_albedo()->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(8, out->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(9, frames.view->GetGPUVirtualAddress());
    uint32_t constants[7] = {width};
    manager.AlphaLimits(constants + 1);
    constants[4] = manager.albedo_tiles();
    constants[5] = environment_instances;
    constants[6] = manager.section_slots();
    list->SetComputeRoot32BitConstants(10, 7, constants, 0);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  };
  const auto run_probe = [&](uint32_t environment_instances) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      record_probe(list, heap->GetGPUDescriptorHandleForHeapStart(), manager.tlas()->GetGPUVirtualAddress(),
                   environment_instances);
    });
    return gpu.ReadArray<uint32_t>(out, size_t{width} * height * 4);
  };
  const std::vector<uint32_t> probe = run_probe(traced.instances);
  float rect[4];  // min x, y; size x, y
  memcpy(rect, frames.view_bytes.data() + FF7RT_VIEW_RECT_MIN, 8);
  memcpy(rect + 2, frames.view_bytes.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE, 8);
  const uint32_t rx = static_cast<uint32_t>(rect[0]), ry = static_cast<uint32_t>(rect[1]);
  const uint32_t rw = std::min(static_cast<uint32_t>(rect[2]), width - rx),
                 rh = std::min(static_cast<uint32_t>(rect[3]), height - ry);
  // G-buffer C's colours as the GPU decodes them (tests/srgb_table.hlsl): its sRGB decode is not the formula's to the
  // last bit, and the sections' sums quantize what it gives.
  float srgb[256] = {};
  {
    std::vector<uint8_t> ramp(256 * 4, 0);
    for (uint32_t i = 0; i < 256; ++i) ramp[i * 4 + 2] = static_cast<uint8_t>(i);  // B8G8R8A8: red is byte 2
    ID3D12Resource* ramp_texture = ff7rt::test::UploadTexture(gpu, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 256, 1, {ramp});
    D3D12_DESCRIPTOR_RANGE1 ramp_range = {
        D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
    ID3D12RootSignature* ramp_root = ff7rt::compute::MakeRootSignature(
        gpu.device,
        {ff7rt::compute::RootTable(&ramp_range), ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none)},
        "sRGB table", &error);
    ID3D12PipelineState* ramp_pso =
        ramp_root == nullptr
            ? nullptr
            : ff7rt::compute::MakePipeline(gpu.device, ramp_root, kSrgbTable, sizeof(kSrgbTable), "sRGB table", &error);
    ID3D12DescriptorHeap* ramp_heap = nullptr;
    gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&ramp_heap));
    if (ramp_texture == nullptr || ramp_pso == nullptr || ramp_heap == nullptr) {
      std::printf("the sRGB table could not be made: %s\n", error.c_str());
      return 2;
    }
    gpu.device->CreateShaderResourceView(ramp_texture, nullptr, ramp_heap->GetCPUDescriptorHandleForHeapStart());
    ID3D12Resource* table = gpu.Uav(256 * 4);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &ramp_heap);
      list->SetComputeRootSignature(ramp_root);
      list->SetPipelineState(ramp_pso);
      list->SetComputeRootDescriptorTable(0, ramp_heap->GetGPUDescriptorHandleForHeapStart());
      list->SetComputeRootUnorderedAccessView(1, table->GetGPUVirtualAddress());
      list->Dispatch(4, 1, 1);
    });
    const std::vector<float> decoded = gpu.ReadArray<float>(table, 256);
    float most = 0;
    uint32_t differ = 0;
    for (uint32_t i = 0; i < 256; ++i) {
      srgb[i] = decoded[i];
      const float off = std::fabs(decoded[i] - FromSrgb(i / 255.0f));
      most = std::max(most, off);
      differ += off > 1e-6f;
    }
    std::printf(
        "the GPU's sRGB decode against the formula: %u of the 256 values off by more than 1e-6, by at most "
        "%.6f\n",
        differ, most);
    for (IUnknown* u : std::initializer_list<IUnknown*>{ramp_texture, ramp_root, ramp_pso, ramp_heap, table})
      ff7rt::compute::Release(u);
  }
  // The G-buffer's albedo at (x, y) of the view rect: C's colour (as the GPU decodes it) x (1 - B's metallic), linear.
  const auto game_albedo_at = [&](uint32_t x, uint32_t y, float albedo[3]) {
    const size_t g = (size_t{ry + y} * width + rx + x) * 4;
    const float metal = gbuffer_b[g + 2] / 255.0f;
    albedo[0] = srgb[gbuffer_c[g + 2]] * (1 - metal);
    albedo[1] = srgb[gbuffer_c[g + 1]] * (1 - metal);
    albedo[2] = srgb[gbuffer_c[g]] * (1 - metal);
  };
  const auto difference = [](const float* a, const float* b) {
    return std::max({std::fabs(a[0] - b[0]), std::fabs(a[1] - b[1]), std::fabs(a[2] - b[2])});
  };
  std::vector<float> per_texel, per_material, picture;
  uint32_t no_hit = 0, neutral = 0, draw_hits = 0;
  if (!image.empty()) picture.reserve(size_t{rw} * rh * 7);
  for (uint32_t y = 0; y < rh; ++y)
    for (uint32_t x = 0; x < rw; ++x) {
      const uint32_t* p = probe.data() + (size_t{y} * width + x) * 4;
      float game_albedo[3], ours[3];
      game_albedo_at(x, y, game_albedo);
      memcpy(ours, p, 12);
      if (!image.empty()) {
        picture.insert(picture.end(), ours, ours + 3);
        picture.insert(picture.end(), game_albedo, game_albedo + 3);
        float code;
        memcpy(&code, &p[3], 4);
        picture.push_back(code);
      }
      const uint32_t code = p[3];
      if (code == kProbeNone) {
        ++no_hit;
      } else if (code == kProbeNeutral) {
        ++neutral;
      } else if (code >= kProbeTile && code < kProbeSection) {
        const uint32_t tile = code - kProbeTile;
        float mean[3];
        for (int k = 0; k < 3; ++k) {
          const auto it = tile_mean_linear[k].find(tile);
          mean[k] = it == tile_mean_linear[k].end() ? 0.35f : it->second;
        }
        per_texel.push_back(difference(ours, game_albedo));
        per_material.push_back(difference(mean, game_albedo));
      } else {
        ++draw_hits;
      }
    }
  const size_t hits = per_texel.size() + neutral;
  const float median = Quantile(per_texel, 0.5f), p90 = Quantile(per_texel, 0.9f);
  const float median_material = Quantile(per_material, 0.5f), p90_material = Quantile(per_material, 0.9f);
  std::printf(
      "primary rays: %u x %u pixels, %zu environment hits, %zu with their tile (%.2f%%), %u the neutral grey; "
      "%u character and prop hits; %u no hit\n",
      rw, rh, hits, per_texel.size(), hits == 0 ? 0.0 : 100.0 * per_texel.size() / hits, neutral, draw_hits, no_hit);
  std::printf(
      "  our albedo against the G-buffer's (largest channel difference): median %.4f, 90th percentile %.4f; "
      "each material's mean colour in its place: median %.4f, 90th percentile %.4f\n",
      median, p90, median_material, p90_material);
  check(hits >= 1000, "only " + std::to_string(hits) + " environment hits");
  if (!placeholders) check(per_texel.size() * 100 >= hits * 99, "coverage below 99%");
  check(median <= 0.02f && p90 <= 0.08f, "our albedo off the G-buffer's");
  check(median < median_material && p90 < p90_material, "the texels no nearer the G-buffer than the materials' means");
  if (!image.empty()) {
    std::ofstream file(image, std::ios::binary);
    const uint32_t size[2] = {rw, rh};
    file.write(reinterpret_cast<const char*>(size), 8);
    file.write(reinterpret_cast<const char*>(picture.data()), picture.size() * 4);
  }

  // The pool over later rounds: a group seen goes on getting rounds (Manager::RoundDue: a few in quick succession,
  // one in each list, then a wait), which claim nothing new; each round's unclaimed tiles go back to the pool when it
  // is read back, so once no round is in flight the tiles in use are the groups' own.
  const auto held_tiles = [&]() {
    size_t held = 0;
    for (const auto& [e, x] : elements) {
      uint32_t table = 0;
      std::vector<uint32_t> tiles;
      if (manager.AlbedoOf(x.fingerprint, &table, &tiles)) held += tiles.size();
    }
    return held;
  };
  const size_t held_before = held_tiles();
  const uint64_t rounds_before = manager.stats().albedo_rounds;
  for (int i = 0; i < 400 || (manager.capture_rounds_in_flight() != 0 && i < 800); ++i) frames.Run();
  const uint64_t later_rounds = manager.stats().albedo_rounds - rounds_before;
  std::printf(
      "the pool after %llu later rounds (400 frames and on to none in flight): %u tiles in use, the groups "
      "hold %zu (%zu before)\n",
      static_cast<unsigned long long>(later_rounds), manager.albedo_tiles_in_use(), held_tiles(), held_before);
  check(later_rounds >= 4, "only " + std::to_string(later_rounds) + " later rounds");
  check(held_tiles() == held_before && manager.albedo_tiles_in_use() == held_before,
        "the pool's tiles in use are not the groups' own");

  // The characters' and props' sections. Their G-buffers as the game's light draws read them: A (the AO pass in game
  // form reads its normals), B, and C through an sRGB view, in the game's heap: for SampleCS the scene depth, A, B and
  // C; for the pass in game form its own five (tests/pixel_pass.hpp).
  ID3D12Resource* gbuffer_a_texture =
      ff7rt::test::PixelTexture(gpu, gbuffer_a, width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  ID3D12Resource* gbuffer_b_texture =
      ff7rt::test::PixelTexture(gpu, gbuffer_b, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  ID3D12Resource* gbuffer_c_texture =
      ff7rt::test::PixelTexture(gpu, gbuffer_c, width, height, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
  uint32_t sample_table = 0, pass_table = 0;
  if (gbuffer_a_texture == nullptr || gbuffer_b_texture == nullptr || gbuffer_c_texture == nullptr ||
      !game.arena.Take(4, &sample_table) || !game.arena.Take(5, &pass_table)) {
    std::printf("the G-buffers could not be made\n");
    return 2;
  }
  {
    uint32_t at = sample_table;
    for (ID3D12Resource* r : {frames.depth, gbuffer_a_texture, gbuffer_b_texture, gbuffer_c_texture})
      gpu.device->CreateShaderResourceView(r, nullptr, game.arena.Cpu(at++));
  }
  D3D12_DESCRIPTOR_RANGE1 sample_ranges[2] = {
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 7, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0}};
  std::vector<D3D12_ROOT_PARAMETER1> sample_params = {ff7rt::compute::RootTable(&sample_ranges[0])};
  for (UINT i = 3; i <= 6; ++i)
    sample_params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0, none));
  sample_params.push_back(ff7rt::compute::RootTable(&sample_ranges[1]));
  sample_params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 5, 0, none));  // learns into them
  sample_params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, none));
  sample_params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  sample_params.push_back(ff7rt::compute::RootConstants(0, 99, 6));
  ID3D12RootSignature* sample_root =
      ff7rt::compute::MakeRootSignature(gpu.device, sample_params, "section sampling", &error);
  ID3D12PipelineState* sample_pso =
      sample_root == nullptr ? nullptr
                             : ff7rt::compute::MakePipeline(gpu.device, sample_root, kSectionSample,
                                                            sizeof(kSectionSample), "section sampling", &error);
  if (sample_pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  // The compute form of the passes' sampling at `cell` against `tlas`, in a list with the game's heap bound.
  const auto record_sampling = [&](ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS tlas, uint32_t cell) {
    list->SetComputeRootSignature(sample_root);
    list->SetPipelineState(sample_pso);
    list->SetComputeRootDescriptorTable(0, game.arena.Gpu(sample_table));
    list->SetComputeRootShaderResourceView(1, tlas);
    list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
    list->SetComputeRootDescriptorTable(5, game.arena.Gpu(sample_table + 3));
    list->SetComputeRootUnorderedAccessView(6, manager.albedo_records()->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(7, manager.section_albedo()->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(8, frames.view->GetGPUVirtualAddress());
    uint32_t constants[6] = {};
    manager.AlphaLimits(constants);
    constants[3] = cell;
    constants[4] = manager.section_slots();
    list->SetComputeRoot32BitConstants(9, 6, constants, 0);
    const uint32_t cells_x = (rw + kSampleGrid - 1) / kSampleGrid, cells_y = (rh + kSampleGrid - 1) / kSampleGrid;
    list->Dispatch((cells_x + 7) / 8, (cells_y + 7) / 8, 1);
  };
  const size_t section_bytes = size_t{manager.section_slots()} * ff7rt::survey::kSectionBytes;

  // 256 frames' sampling, each where our pass would run at the sun's draw, with the cell its scene gives; then a frame
  // whose scene takes the last one's sums in.
  std::vector<uint32_t> cells;
  frames.at_sun_draw = [&](ID3D12GraphicsCommandList* list, const ff7rt::capture::Manager::SceneView& scene) {
    if (scene.sample_cell == ff7rt::survey::kNoSampleCell) return;
    cells.push_back(scene.sample_cell);
    record_sampling(list, scene.tlas, scene.sample_cell);
  };
  frames.sun_scene = true;
  for (int i = 0; i < 256; ++i) frames.Run();
  frames.at_sun_draw = nullptr;
  frames.Run();
  frames.sun_scene = false;
  {
    std::vector<uint32_t> distinct = cells;
    std::sort(distinct.begin(), distinct.end());
    distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
    check(cells.size() == 256 && distinct.size() == 256, "the samplings took " + std::to_string(cells.size()) +
                                                             " cells, " + std::to_string(distinct.size()) +
                                                             " distinct, not every one of the 256");
  }
  const std::vector<uint8_t> sections_bytes = gpu.Read(manager.section_albedo(), section_bytes);
  // Each pixel's section, by a probe through the scene the sampling traced: a frame's own, with the characters and
  // props the game casts with (a check's scene also holds those drawn for checks alone, which the frames' leave out).
  // Read the environment and section codes separately so the test can check learned colours too.
  // The probe at a sun's draw whose scene samples (the sections' and the albedo records' buffers in unordered access):
  // the frame's scene, `environment_instances` its instances taken as the environment's.
  const auto probe_at_sun_draw = [&](ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS tlas,
                                     uint32_t environment_instances) {
    for (ID3D12Resource* r : {manager.section_albedo(), manager.albedo_records()})
      ff7rt::compute::Transition(list, r, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    record_probe(list, game.arena.Gpu(sample_table), tlas, environment_instances);
    for (ID3D12Resource* r : {manager.section_albedo(), manager.albedo_records()})
      ff7rt::compute::Transition(list, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  };
  frames.at_sun_draw = [&](ID3D12GraphicsCommandList* list, const ff7rt::capture::Manager::SceneView& scene) {
    probe_at_sun_draw(list, scene.tlas, scene.environment_instances);
  };
  frames.sun_scene = true;
  frames.Run();
  frames.sun_scene = false;
  frames.at_sun_draw = nullptr;
  const std::vector<uint32_t> probe_after = gpu.ReadArray<uint32_t>(out, size_t{width} * height * 4);
  if (placeholders) {
    size_t tiles = 0, coloured = 0, missing = 0;
    std::vector<float> learned_error, white_error;
    for (uint32_t y = 0; y < rh; ++y)
      for (uint32_t x = 0; x < rw; ++x) {
        const uint32_t* p = probe_after.data() + 4 * (size_t{y} * width + x);
        if (p[3] >= kProbeTile && p[3] < kProbeSection) ++tiles;
        if (p[3] != kProbeNeutral) continue;
        float value[3], actual[3];
        memcpy(value, p, 12);
        if (value[0] == 0.35f && value[1] == 0.35f && value[2] == 0.35f) {
          ++missing;
          continue;
        }
        ++coloured;
        game_albedo_at(x, y, actual);
        const float white[3] = {1, 1, 1};
        learned_error.push_back(difference(value, actual));
        white_error.push_back(difference(white, actual));
      }
    std::printf(
        "After 256 samples: %u white placeholders, %zu tiled, %zu learned, %zu grey. "
        "Median error %.4f vs white %.4f\n",
        placeholders, tiles, coloured, missing, Quantile(learned_error, 0.5f), Quantile(white_error, 0.5f));
    check(tiles * 100 >= per_texel.size() * 99, "lost textured surfaces after sampling");
    check(coloured * 100 >= neutral * 99 && coloured * 100 >= (coloured + missing) * 99,
          "learned coverage of untiled surfaces below 99%");
    check(!learned_error.empty() && Quantile(learned_error, 0.5f) < Quantile(white_error, 0.5f) &&
              Quantile(learned_error, 0.9f) < Quantile(white_error, 0.9f),
          "learning did not improve white placeholders");
  }
  const auto slot_at = [&](uint32_t x, uint32_t y) -> uint32_t {  // ~0: no section there
    const uint32_t code = probe_after[(size_t{y} * width + x) * 4 + 3];
    return (code & 0xC0000000u) == kProbeSection ? code & 0x3FFFFFFFu : ~0u;
  };
  // The CPU's own: per frame the sums of its cell's pixels by section (in the GPU's fixed point), blended as Finalize
  // blends; and each section's plain mean over all its pixels.
  struct Emulated {
    float average[3] = {}, weight = 0;
    double sum[3] = {}, square = 0;  // for the plain mean and the spread
    uint64_t pixels = 0;
  };
  std::map<uint32_t, Emulated> emulated;
  for (const uint32_t cell : cells) {
    std::map<uint32_t, std::array<uint64_t, 4>> sums;
    for (uint32_t y = (cell >> 8) & 0xFFu; y < rh; y += kSampleGrid)
      for (uint32_t x = cell & 0xFFu; x < rw; x += kSampleGrid) {
        const uint32_t slot = slot_at(x, y);
        if (slot == ~0u) continue;
        float a[3];
        game_albedo_at(x, y, a);
        std::array<uint64_t, 4>& s = sums[slot];
        for (int k = 0; k < 3; ++k)
          s[k] += static_cast<uint32_t>(std::clamp(a[k], 0.0f, 1.0f) * ff7rt::survey::kSectionSumScale + 0.5f);
        ++s[3];
        Emulated& e = emulated[slot];
        for (int k = 0; k < 3; ++k) e.sum[k] += a[k];
        e.square += double{a[0]} * a[0] + double{a[1]} * a[1] + double{a[2]} * a[2];
        ++e.pixels;
      }
    for (const auto& [slot, s] : sums) {
      Emulated& e = emulated[slot];
      const float n = static_cast<float>(s[3]);
      const float weight = std::min(e.weight + n, static_cast<float>(ff7rt::survey::kSectionWeightCap));
      for (int k = 0; k < 3; ++k) {
        const float mean = static_cast<float>(s[k]) / (n * ff7rt::survey::kSectionSumScale);
        e.average[k] = e.average[k] + (mean - e.average[k]) * std::min(n / weight, 1.0f);
      }
      e.weight = weight;
    }
  }
  float worst_emulated = 0, worst_plain = 0;
  uint32_t weights_differ = 0, plain_checked = 0, off_emulated = 0;
  std::vector<float> spreads;
  for (const auto& [slot, e] : emulated) {
    float gpu_average[4];
    memcpy(gpu_average, sections_bytes.data() + size_t{slot} * ff7rt::survey::kSectionBytes, 16);
    weights_differ += gpu_average[3] != e.weight;
    float off = 0;
    for (int k = 0; k < 3; ++k) {
      off = std::max(off, std::fabs(gpu_average[k] - e.average[k]));
      if (e.pixels >= 16)
        worst_plain = std::max(worst_plain, std::fabs(gpu_average[k] - static_cast<float>(e.sum[k] / e.pixels)));
    }
    worst_emulated = std::max(worst_emulated, off);
    off_emulated += off > 1e-6f;
    plain_checked += e.pixels >= 16;
    const double mean_square =
        (e.sum[0] * e.sum[0] + e.sum[1] * e.sum[1] + e.sum[2] * e.sum[2]) / (double(e.pixels) * e.pixels);
    spreads.push_back(static_cast<float>(std::sqrt(std::max(0.0, e.square / e.pixels - mean_square))));
  }
  std::printf(
      "sections: %zu seen over the 256 samplings (%u with at least 16 samples); their averages against the "
      "CPU's blend of the same samples off by at most %.7f (%u sections by more than 1e-6; weights differ "
      "on %u), against each one's plain mean by at most %.4f; the per-pixel spread about the mean (RMS over "
      "the channels): median %.3f, 90th percentile %.3f\n",
      emulated.size(), plain_checked, worst_emulated, off_emulated, weights_differ, worst_plain,
      Quantile(spreads, 0.5f), Quantile(spreads, 0.9f));
  check(emulated.size() >= 8, "only " + std::to_string(emulated.size()) + " sections seen");
  check(weights_differ == 0, std::to_string(weights_differ) + " sections' sample counts differ from the CPU's");
  check(worst_emulated <= 1e-5f, "the averages off the CPU's blend");
  check(worst_plain <= 0.01f, "the averages off the plain means");

  // Primary rays on the characters' and props' pixels: a section's average against the G-buffer pixel by pixel (a
  // constant a section against the textures' detail), and the neutral grey in its place.
  std::vector<float> per_section, per_grey;
  for (uint32_t y = 0; y < rh; ++y)
    for (uint32_t x = 0; x < rw; ++x) {
      if (slot_at(x, y) == ~0u) continue;
      float game_albedo[3], ours[3];
      const float grey[3] = {0.35f, 0.35f, 0.35f};
      game_albedo_at(x, y, game_albedo);
      memcpy(ours, probe_after.data() + (size_t{y} * width + x) * 4, 12);
      per_section.push_back(difference(ours, game_albedo));
      per_grey.push_back(difference(grey, game_albedo));
    }
  std::printf(
      "  on %zu character and prop pixels, our albedo against the G-buffer's: median %.4f, 90th percentile "
      "%.4f; the neutral grey's: median %.4f, 90th percentile %.4f\n",
      per_section.size(), Quantile(per_section, 0.5f), Quantile(per_section, 0.9f), Quantile(per_grey, 0.5f),
      Quantile(per_grey, 0.9f));
  check(!per_section.empty() && Quantile(per_section, 0.5f) < Quantile(per_grey, 0.5f) &&
            Quantile(per_section, 0.9f) < Quantile(per_grey, 0.9f),
        "the sections' averages no nearer the G-buffer than the neutral grey");

  // Environment meshes whose material has no tile (src/geometry/learned_albedo.hlsli; docs/plan.md, "A place first
  // seen"): with every tile taken from the records, as before a place's capture lands, 256 frames' sampling (every
  // pixel once) learn each seen mesh's colour from the G-buffer; primary rays on the environment's pixels then take it:
  // on 99% of them, nearer the G-buffer than the neutral grey, and about as near as each material's mean colour from
  // its tile (the learned colour is a mesh's blend of samples, an eighth a sample). The records are given back after.
  {
    uint32_t limits[3] = {};
    manager.AlphaLimits(limits);
    const std::vector<uint32_t> saved = gpu.ReadArray<uint32_t>(manager.albedo_records(), limits[0]);
    std::vector<uint32_t> untiled = saved;
    size_t taken = 0;
    for (uint32_t& r : untiled)
      if ((r >> 30) == 3) r = 0, ++taken;
    const auto write_records = [&](const std::vector<uint32_t>& records) {
      ID3D12Resource* staging = gpu.Upload(records);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(manager.albedo_records(), 0, staging, 0, records.size() * 4);
      });
      staging->Release();
    };
    const auto measure = [&](const std::vector<uint32_t>& image_words, std::vector<float>& errors,
                             std::vector<float>& grey_errors) {
      size_t grey_pixels = 0;
      for (uint32_t y = 0; y < rh; ++y)
        for (uint32_t x = 0; x < rw; ++x) {
          const uint32_t* p = image_words.data() + (size_t{y} * width + x) * 4;
          if (p[3] != kProbeNeutral) continue;
          float game_albedo[3], ours[3];
          const float grey[3] = {0.35f, 0.35f, 0.35f};
          game_albedo_at(x, y, game_albedo);
          memcpy(ours, p, 12);
          if (ours[0] == grey[0] && ours[1] == grey[1] && ours[2] == grey[2]) {
            ++grey_pixels;
            continue;
          }
          errors.push_back(difference(ours, game_albedo));
          grey_errors.push_back(difference(grey, game_albedo));
        }
      return grey_pixels;
    };

    // A whole cut in one dispatch. Hide the tiles and any colours previously learned in their absence. Read the
    // same camera rays as below before the next frame has a chance to update the records.
    ff7rt::screen::Pass pass;
    if (!pass.Initialize(gpu.device, &error)) {
      std::printf("%s\n", error.c_str());
      return 2;
    }
    auto* fit = gpu.Uav(4);
    ff7rt::screen::EmissiveUavInputs in;
    in.depth = game.arena.Gpu(sample_table);
    in.gbuffer_b = game.arena.Gpu(sample_table + 2);
    in.gbuffer_c = game.arena.Gpu(sample_table + 3);
    in.view = frames.view->GetGPUVirtualAddress();
    in.fit = fit->GetGPUVirtualAddress();
    in.width = width;
    in.height = height;
    auto cold = untiled;
    for (auto& r : cold)
      if ((r >> 30) < 2) r &= 0xC0000000u;
    write_records(cold);
    frames.at_sun_draw = [&](ID3D12GraphicsCommandList* list, const ff7rt::capture::Manager::SceneView& scene) {
      in.tlas = scene.tlas;
      in.records = scene.records;
      in.uv_soup = scene.uv_soup;
      in.masks = scene.masks;
      in.albedo_records = scene.albedo_records;
      memcpy(in.alpha_limits, scene.alpha_limits, sizeof(in.alpha_limits));
      check(pass.RecordEnvironmentAtCut(list, in), "the environment pass at a cut did not run");
      probe_at_sun_draw(list, scene.tlas, scene.environment_instances);
    };
    frames.sun_scene = true;
    frames.Run();
    frames.at_sun_draw = nullptr;
    frames.sun_scene = false;
    fit->Release();
    pass.Shutdown();
    std::vector<float> first, grey;
    const size_t missing = measure(gpu.ReadArray<uint32_t>(out, size_t{width} * height * 4), first, grey);
    const size_t visible = missing + first.size();
    std::printf("First frame without tiles learned %zu of %zu environment pixels. Median error %.4f vs grey %.4f\n",
                first.size(), visible, Quantile(first, 0.5f), Quantile(grey, 0.5f));
    check(visible >= 1000 && first.size() * 100 >= visible * 95, "low coverage of untiled surfaces at a cut");
    check(!first.empty() && Quantile(first, 0.5f) < Quantile(grey, 0.5f), "no improvement over grey at a cut");

    write_records(untiled);
    frames.at_sun_draw = [&](ID3D12GraphicsCommandList* list, const ff7rt::capture::Manager::SceneView& scene) {
      if (scene.sample_cell != ff7rt::survey::kNoSampleCell) record_sampling(list, scene.tlas, scene.sample_cell);
    };
    frames.sun_scene = true;
    for (int i = 0; i < 256; ++i) frames.Run();
    frames.at_sun_draw = [&](ID3D12GraphicsCommandList* list, const ff7rt::capture::Manager::SceneView& scene) {
      probe_at_sun_draw(list, scene.tlas, scene.environment_instances);
    };
    frames.Run();
    frames.at_sun_draw = nullptr;
    frames.sun_scene = false;
    const std::vector<uint32_t> learned = gpu.ReadArray<uint32_t>(manager.albedo_records(), limits[0]);
    const std::vector<uint32_t> probe_learned = gpu.ReadArray<uint32_t>(out, size_t{width} * height * 4);
    size_t learned_records = 0, tiled_again = 0;
    for (size_t i = 0; i < learned.size(); ++i) {
      if ((saved[i] >> 30) != 3) continue;
      learned_records += (learned[i] >> 30) == 0 && (learned[i] & ff7rt::survey::kAlbedoLearned) != 0;
      tiled_again += (learned[i] >> 30) == 3;
    }
    std::vector<float> per_learned, learned_grey;
    const size_t grey_pixels = measure(probe_learned, per_learned, learned_grey);
    const size_t env_pixels = per_learned.size() + grey_pixels;
    std::printf(
        "environment meshes without their tile: %zu records' tiles taken, %zu of them learned a colour over 256 "
        "samplings (%zu given their tile again meanwhile); on %zu environment pixels, %zu learned (%.2f%%): their "
        "colour against the G-buffer's median %.4f, 90th percentile %.4f; the neutral grey's median %.4f, 90th "
        "percentile %.4f (each material's mean colour from its tile: %.4f, %.4f)\n",
        taken, learned_records, tiled_again, env_pixels, per_learned.size(),
        env_pixels == 0 ? 0.0 : 100.0 * per_learned.size() / env_pixels, Quantile(per_learned, 0.5f),
        Quantile(per_learned, 0.9f), Quantile(learned_grey, 0.5f), Quantile(learned_grey, 0.9f), median_material,
        p90_material);
    check(env_pixels >= 1000 && per_learned.size() * 100 >= env_pixels * 99,
          "the environment's meshes without a tile did not learn their colour on 99% of their pixels");
    check(!per_learned.empty() && Quantile(per_learned, 0.5f) < Quantile(learned_grey, 0.5f) &&
              Quantile(per_learned, 0.9f) < Quantile(learned_grey, 0.9f),
          "the learned colours no nearer the G-buffer than the neutral grey");
    check(Quantile(per_learned, 0.5f) <= median_material + 0.01f && Quantile(per_learned, 0.9f) <= p90_material + 0.02f,
          "the learned colours further from the G-buffer than the materials' means");
    write_records(saved);
  }

  // The game form: the AO pass at its stand-in draw samples one cell (its pixel shader, src/direct/screen_pass.cpp) and
  // must add exactly what the compute form adds there, both against a new check's scene (its BLASes current).
  {
    frames.Check("a check for the game form");
    const uint32_t cell = ff7rt::survey::SectionSampleCell(0);
    const std::vector<uint8_t> before = gpu.Read(manager.section_albedo(), section_bytes);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &game.arena.heap);
      record_sampling(list, manager.tlas()->GetGPUVirtualAddress(), cell);
    });
    const std::vector<uint8_t> compute_form = gpu.Read(manager.section_albedo(), section_bytes);
    ID3D12Resource* staging = gpu.Upload(before);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(manager.section_albedo(), 0, staging, 0, section_bytes);
    });
    staging->Release();
    ff7rt::screen::Inputs in;
    in.kind = ff7rt::screen::Kind::kAo;
    in.view = frames.view->GetGPUVirtualAddress();
    const std::vector<uint8_t> zeros(size_t{width} * height, 0);
    const PassTexture ao_texture = {DXGI_FORMAT_R8_UNORM, 1, &zeros, &zeros};
    std::string why;
    const PixelPassResult r = CheckPixelPass(
        gpu, game.arena, pass_table, in, frames.depth, gbuffer_a_texture, gbuffer_b_texture, gbuffer_c_texture,
        ao_texture, width, height, &why, [&](ID3D12GraphicsCommandList*, ff7rt::screen::Inputs* pass_in) {
          pass_in->tlas = manager.tlas()->GetGPUVirtualAddress();
          pass_in->records = manager.records()->GetGPUVirtualAddress();
          pass_in->uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
          pass_in->masks = manager.masks()->GetGPUVirtualAddress();
          manager.AlphaLimits(pass_in->alpha_limits);
          pass_in->albedo_records = manager.albedo_records()->GetGPUVirtualAddress();
          pass_in->sections = manager.section_albedo()->GetGPUVirtualAddress();
          pass_in->section_slots = manager.section_slots();
          pass_in->sample_cell = cell;
          return true;
        });
    const std::vector<uint8_t> game_form = gpu.Read(manager.section_albedo(), section_bytes);
    uint32_t slots_differ = 0;
    uint64_t compute_samples = 0, game_samples = 0;
    for (uint32_t s = 0; s < manager.section_slots(); ++s) {
      const size_t at = size_t{s} * ff7rt::survey::kSectionBytes + 16;
      uint32_t b[4], c[4], g[4];
      memcpy(b, before.data() + at, 16);
      memcpy(c, compute_form.data() + at, 16);
      memcpy(g, game_form.data() + at, 16);
      bool same = true;
      for (int k = 0; k < 4; ++k) same = same && c[k] - b[k] == g[k] - b[k];
      slots_differ += !same;
      compute_samples += c[3] - b[3];
      game_samples += g[3] - b[3];
    }
    std::printf(
        "the AO pass in game form sampling cell %u: %s; %llu samples (the compute form's %llu), slots whose "
        "sums differ %u\n",
        cell, r.ran ? "ran" : why.c_str(), static_cast<unsigned long long>(game_samples),
        static_cast<unsigned long long>(compute_samples), slots_differ);
    check(r.ran, "the AO pass in game form did not run: " + why);
    check(compute_samples != 0 && slots_differ == 0, "the game form's sampling is not the compute form's");
  }

  // A section dropped gives its slot back (after the quarantine), and a slot taken again starts from a cleared average.
  {
    const std::vector<uint32_t> held = manager.SectionSlots();
    const std::vector<uint8_t> before = gpu.Read(manager.section_albedo(), section_bytes);
    frames.draws = false;
    // Sections the game does not cast with age in checks (taken for checks alone), the others in frames.
    for (int i = 0; i < 3; ++i) frames.Check("a check without the draws");
    for (int i = 0; i < 200; ++i) frames.Run();
    const uint32_t in_use_dropped = manager.section_slots_in_use();
    const size_t kept_dropped = manager.SectionSlots().size();
    frames.draws = true;
    frames.sun_scene = true;  // its scene clears the new slots (no sampling: no hook)
    const uint64_t resets_before = manager.stats().section_resets;
    frames.Run();
    frames.sun_scene = false;
    const std::vector<uint32_t> retaken = manager.SectionSlots();
    const std::vector<uint8_t> after = gpu.Read(manager.section_albedo(), section_bytes);
    uint32_t cleared = 0, had_average = 0;
    for (const uint32_t slot : retaken) {
      float b[4], a[4];
      uint32_t sums[4];
      memcpy(b, before.data() + size_t{slot} * ff7rt::survey::kSectionBytes, 16);
      memcpy(a, after.data() + size_t{slot} * ff7rt::survey::kSectionBytes, 16);
      memcpy(sums, after.data() + size_t{slot} * ff7rt::survey::kSectionBytes + 16, 16);
      had_average += b[3] > 0;
      cleared += a[0] == 0 && a[1] == 0 && a[2] == 0 && a[3] == 0 && sums[0] == 0 && sums[1] == 0 && sums[2] == 0 &&
                 sums[3] == 0;
    }
    const uint64_t resets = manager.stats().section_resets - resets_before;
    std::printf(
        "slots: %zu held; 3 checks and 200 frames without the draws: %u in use, %zu sections keep one; drawn "
        "again: %zu taken (%u of them held an average before), %llu cleared by the scene, %u read back "
        "cleared\n",
        held.size(), in_use_dropped, kept_dropped, retaken.size(), had_average, static_cast<unsigned long long>(resets),
        cleared);
    check(in_use_dropped == 0 && kept_dropped == 0, "the dropped sections' slots not given back");
    check(!retaken.empty() && resets >= retaken.size() && cleared == retaken.size(),
          "the slots taken again did not start cleared");
    check(had_average != 0, "no slot taken again had held an average (the check shows nothing)");
  }

  {
    // The sections' running means never step past their frame's mean (section_albedo.hlsl's Finalize; 2026-12-11: a
    // glowing prop near the camera gave its section more emissive samples in a frame than twice the weight's cap, and
    // its glow, stepped at n / weight past its own mean, grew 2x a frame with the sign turning, to 10^20 in a hall
    // run that went white). Two slots finalized twice from the same frame sums: one past both caps (40000
    // albedo samples of 0.25 on 0.5 at its cap, 20000 emissive samples of 200 nits on 100 at its cap: the blend
    // before gave -0.110 and 588, then 0.770 and -1308), at its frame's means at once and held there; one within
    // them (100 samples of 0.25 and of 20 nits on 0.5 and 10 at a weight of 100): the plain means of all.
    std::string finalize_error;
    ID3D12RootSignature* section_root = ff7rt::compute::MakeRootSignature(
        gpu.device,
        {ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 9, 0),
         ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0), ff7rt::compute::RootConstants(0, 99, 6)},
        "section albedo", &finalize_error);
    ID3D12PipelineState* finalize =
        section_root == nullptr
            ? nullptr
            : ff7rt::compute::MakePipeline(gpu.device, section_root, kSectionFinalize, sizeof(kSectionFinalize),
                                           "section finalize", &finalize_error);
    check(finalize != nullptr, "the sections' Finalize pipeline: " + finalize_error);
    if (finalize != nullptr) {
      std::vector<uint32_t> words(2 * 16, 0);
      const auto set = [&](uint32_t slot, float average, float weight, uint32_t n, float sample, float glow,
                           float glow_weight, uint32_t glow_n, float glow_sample) {
        uint32_t* w = words.data() + slot * 16;
        const uint32_t q = static_cast<uint32_t>(sample * ff7rt::survey::kSectionSumScale + 0.5f) * n;
        const uint32_t eq = static_cast<uint32_t>(glow_sample * ff7rt::survey::kEmissiveSumScale + 0.5f) * glow_n;
        for (int k = 0; k < 3; ++k) {
          memcpy(&w[k], &average, 4);
          w[4 + k] = q;
          memcpy(&w[8 + k], &glow, 4);
          w[12 + k] = eq;
        }
        memcpy(&w[3], &weight, 4);
        w[7] = n;
        memcpy(&w[11], &glow_weight, 4);
        w[15] = glow_n;
      };
      set(0, 0.5f, float(ff7rt::survey::kSectionWeightCap), 40000, 0.25f, 100.0f,
          float(ff7rt::survey::kEmissiveWeightCap), 20000, 200.0f);
      set(1, 0.5f, 100.0f, 100, 0.25f, 10.0f, 100.0f, 100, 20.0f);
      ID3D12Resource* sections = gpu.Uav(words.size() * 4);
      ID3D12Resource* staged = gpu.Upload(words);  // (also the root SRV of resets, which Finalize does not read)
      std::vector<float> after[2];
      for (int round = 0; round < 2; ++round) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {  // the whole slots, then their frame sums alone again
          for (uint32_t slot = 0; slot < 2; ++slot)
            for (uint32_t at : {0u, 16u, 32u, 48u})
              if (round == 0 || at == 16u || at == 48u)
                list->CopyBufferRegion(sections, slot * 64 + at, staged, slot * 64 + at, 16);
        });
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->SetComputeRootSignature(section_root);
          list->SetComputeRootShaderResourceView(0, staged->GetGPUVirtualAddress());
          list->SetComputeRootUnorderedAccessView(1, sections->GetGPUVirtualAddress());
          const uint32_t constants[6] = {0, 0, 0, ff7rt::survey::kNoSampleCell, 2, 0};
          list->SetComputeRoot32BitConstants(2, 6, constants, 0);
          list->SetPipelineState(finalize);
          list->Dispatch(1, 1, 1);
        });
        after[round] = gpu.ReadArray<float>(sections, words.size());
      }
      // Each round's albedo and glow of each slot (channel 0; the three alike), and what they must be.
      const float want[2][2][2] = {{{0.25f, 200.0f}, {0.375f, 15.0f}}, {{0.25f, 200.0f}, {1.0f / 3, 50.0f / 3}}};
      float off = 0;
      for (int round = 0; round < 2; ++round)
        for (uint32_t slot = 0; slot < 2; ++slot)
          for (int k = 0; k < 3; ++k) {
            off = std::max(off, std::fabs(after[round][slot * 16 + k] - want[round][slot][0]));
            off = std::max(off, std::fabs(after[round][slot * 16 + 8 + k] - want[round][slot][1]) / 200.0f);
          }
      std::printf(
          "the sections' blend past its caps (a frame of 40000 albedo samples, 20000 emissive): %.4f and "
          "%.2f nits, then %.4f and %.2f (its frame's means 0.25 and 200); within them %.4f and %.2f, then "
          "%.4f and %.2f (the plain means 0.3333 and 16.67)\n",
          after[0][0], after[0][8], after[1][0], after[1][8], after[0][16], after[0][24], after[1][16], after[1][24]);
      check(off <= 1e-5f, "the sections' blend stepped past a frame's mean, or off the plain mean within its caps");
      sections->Release();
      staged->Release();
      finalize->Release();
    }
    if (section_root != nullptr) section_root->Release();
  }

  gbuffer_a_texture->Release();
  gbuffer_b_texture->Release();
  gbuffer_c_texture->Release();
  sample_pso->Release();
  sample_root->Release();
  out->Release();
  heap->Release();
  pso->Release();
  root->Release();
  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
