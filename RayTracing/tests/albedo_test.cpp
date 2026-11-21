// Offline test of the materials at hit points (docs/plan.md, "Stage 4") on the Kalm frame: the capture builds Kalm's
// groups 12-13 and its characters and props (as tests/sun_shadow_test.cpp does) and, at the base pass, captures the
// albedo of the materials its batch draws (the fake game's "albedo" folder, tools/export_albedo_reference.py: 18
// materials). Checked:
//  - every material the batch draws has its record (a tile, or none for a material without a base colour), and no
//    other material has one;
//  - each tile against its source: per texel the game's base colour texture and metallic texture decoded on the CPU by
//    the formats' specifications at the mip and the texel the copy reads (game_survey.hlsl, CopyAlbedo): its mean
//    within 1/255 a channel of the source's, every texel within 1/255 of that decode or of NVIDIA's (whose GPUs
//    interpolate BC1's colours with integers, up to 5/255 off the specification: tests/textures.hpp);
//  - primary rays from the camera (tests/albedo_probe.hlsl) through every pixel's surface point: on environment pixels
//    (the hit an environment instance within 10 cm of the depth's surface), our albedo at the hit (src/albedo.hlsli)
//    against the G-buffer's (C's colour, sRGB, x (1 - B's metallic), both linear), the largest of the three channels'
//    differences: median at most 0.02, 90th percentile at most 0.08 (a 64-texel tile against the full texture's
//    detail); and below the same numbers for each material's mean colour in place of its texels (so the UVs pick the
//    right texels);
//  - coverage: at least 99% of those environment hits have their material's tile.
// albedo_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer B raw> <G-buffer C raw>
//             [--gbv] [--image <file>]
//   The raws are tools/rdc_textures.py's mip 0 of G-buffer B and G-buffer C (B8G8R8A8) at the sun's draw 14481.
//   --image: per pixel of the view rect ours and the G-buffer's albedo (linear float3 each) and the probe's code
//   (uint32: 0 no environment hit, 1 the neutral grey, 2 + tile), after uint32 width and height.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "compute.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"
#include "kAlbedoProbe.h"
#include "survey.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace {

using ff7rt::PassKind;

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

float FromSrgb(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

float Quantile(std::vector<float> v, float q) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(q * (v.size() - 1) + 0.5f));
  std::nth_element(v.begin(), v.begin() + k, v.end());
  return v[k];
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 7) {
    std::printf("usage: albedo_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
                "<G-buffer B raw> <G-buffer C raw> [--gbv] [--image <file>]\n");
    return 2;
  }
  bool gbv = false;
  std::string image;
  for (int i = 7; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image = argv[++i];
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::printf("no device\n");
    return 2;
  }
  ff7rt::test::FakeGame game;
  ff7rt::test::SharedPrimitives primitives;
  ff7rt::test::FakeDraws draws;
  std::string error;
  if (!game.Build(gpu, argv[1], &error) || !draws.Load(gpu, argv[4], &error, &primitives, false, &game.arena)) {
    std::printf("fake game: %s\n", error.c_str());
    return 2;
  }
  const int kA = static_cast<int>(PassKind::kAlbedo);
  if (!game.has[kA]) {
    std::printf("the fake game has no albedo capture (its \"albedo\" folder)\n");
    return 2;
  }
  // The materials the batch draws and where their textures are.
  const std::filesystem::path albedo_dir = std::filesystem::path(argv[1]) / "albedo";
  std::vector<DrawnMaterial> drawn;
  {
    std::ifstream file(albedo_dir / "expected.txt");
    std::string line, word;
    while (std::getline(file, line)) {
      std::istringstream in(line);
      DrawnMaterial m;
      if (in >> word && word == "material" && in >> m.element >> m.material >> m.base >> m.metallic >> m.meshlets)
        drawn.push_back(m);
    }
  }
  std::map<int64_t, std::filesystem::path> texture_dirs;
  for (const ff7rt::test::FakeTexture& t : game.textures[kA]) texture_dirs[t.id] = t.dir;
  if (drawn.empty()) {
    std::printf("no drawn materials in %s\n", (albedo_dir / "expected.txt").string().c_str());
    return 2;
  }

  ff7rt::test::Checks check;
  ff7rt::capture::Manager manager;
  ff7rt::test::FakeFrames frames(gpu, game, manager, check, &draws);
  const bool loaded = frames.Load(argv[2], argv[3]);
  const uint32_t width = frames.width, height = frames.height;
  const std::vector<uint8_t> gbuffer_b = ff7rt::test::ReadFile(argv[5]), gbuffer_c = ff7rt::test::ReadFile(argv[6]);
  if (!loaded || gbuffer_b.size() < size_t{width} * height * 4 || gbuffer_c.size() < size_t{width} * height * 4) {
    std::printf("missing inputs\n");
    return 2;
  }
  if (!manager.Initialize(gpu.device, ff7rt::test::FakeSettings(), &error)) {
    std::printf("manager: %s\n", error.c_str());
    return 2;
  }
  const auto& elements = game.expected[kA].elements;
  const auto all_ready = [&]() {
    for (const auto& [e, x] : elements)
      if (!manager.Ready(x.fingerprint)) return false;
    return true;
  };
  frames.RunUntil(all_ready, 300, "the groups built");
  frames.RunUntil([&]() { return manager.stats().albedo_tiles + manager.stats().albedo_none >= drawn.size(); }, 100,
                  "the materials' albedo captured");
  for (int i = 0; i < 5; ++i) frames.Run();  // the records written at a close after the round's readback
  // A check with the characters and props: the rays use its TLAS (environment first, then the draws).
  for (int round = 0; round < 4; ++round) {
    frames.Check("a check with the characters and props");
    if (!frames.checks.empty() && frames.checks.back().draw_instances != 0) break;
  }
  check(!frames.checks.empty() && frames.checks.back().draw_instances != 0, "no check with the characters and props");
  const ff7rt::capture::CheckResult traced =
      frames.checks.empty() ? ff7rt::capture::CheckResult{} : frames.checks.back();
  const ff7rt::capture::Manager::Stats st = manager.stats();
  std::printf("albedo: %llu rounds (%llu claimed), %llu tiles, %llu without a base colour, %llu without room; %d "
              "frames\n",
              static_cast<unsigned long long>(st.albedo_rounds),
              static_cast<unsigned long long>(st.albedo_rounds_claimed),
              static_cast<unsigned long long>(st.albedo_tiles), static_cast<unsigned long long>(st.albedo_none),
              static_cast<unsigned long long>(st.albedo_no_room), frames.frame);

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
  uint32_t tiles_checked = 0;
  uint64_t texels_spec = 0, texels_nvidia = 0;
  float worst_mean = 0, worst_texel = 0;
  for (const DrawnMaterial& m : drawn) {
    const uint32_t record = record_of(m.element, m.material);
    const std::string what = "material " + std::to_string(m.element) + "/" + std::to_string(m.material);
    if (m.base < 0) {
      check(record == ff7rt::survey::kAlbedoNone, what + " without a base colour: record " + std::to_string(record));
      continue;
    }
    const uint32_t tile = record & 0x3FFFFFFFu;
    if ((record >> 30) != 3 || tile >= manager.albedo_tiles() ||
        (size_t{tile} + 1) * ff7rt::survey::kAlbedoTileBytes > pool.size()) {
      check(false, what + " has no tile: record " + std::to_string(record));
      continue;
    }
    SavedTexture base, metallic;
    if (!LoadTexture(texture_dirs[m.base], m.base, &base) || base.format.rfind("BC1", 0) != 0 ||
        (m.metallic >= 0 && (!LoadTexture(texture_dirs[m.metallic], m.metallic, &metallic) ||
                             metallic.format.rfind("BC4", 0) != 0))) {
      check(false, what + ": its textures not loaded as BC1 and BC4");
      continue;
    }
    uint32_t bw, bh, mw = 1, mh = 1;
    const uint32_t bm = TileLevel(base, &bw, &bh), mm = m.metallic >= 0 ? TileLevel(metallic, &mw, &mh) : 0;
    // Per texel: the copy's word against both decodes of the source texel it reads (metallic: BC4's specification).
    double ours_sum[4] = {}, spec_sum[4] = {}, linear_sum[3] = {};
    float texel_max = 0;
    uint32_t worst = 0, worst_word = 0, as_spec = 0, as_nvidia = 0;
    float worst_spec[4] = {}, worst_nvidia[4] = {};
    for (uint32_t t = 0; t < kSide * kSide; ++t) {
      const float u = (t % kSide + 0.5f) / kSide, v = (t / kSide + 0.5f) / kSide;
      const uint32_t bx = std::min(static_cast<uint32_t>(u * bw), bw - 1),
                     by = std::min(static_cast<uint32_t>(v * bh), bh - 1);
      float spec[4], nvidia[4];
      ff7rt::test::Bc1Texel(base.mips[bm], bw, bx, by, spec);
      ff7rt::test::Bc1Texel(base.mips[bm], bw, bx, by, nvidia, ff7rt::test::Bc1Decoder::kNvidia);
      const uint32_t mx = std::min(static_cast<uint32_t>(u * mw), mw - 1),
                     my = std::min(static_cast<uint32_t>(v * mh), mh - 1);
      spec[3] = nvidia[3] = m.metallic < 0 ? 0 : 255 * ff7rt::test::Bc4Texel(metallic.mips[mm], mw, mx, my);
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
    check(texel_max <= 1.0f, what + ": a tile texel off both decodes of its source by " + std::to_string(texel_max) +
                                 " (of 255)");
    std::printf("  %s (%u meshlets): tile %u, base %lld (%ux%u at mip %u of %ux%u), metallic %lld: mean off by "
                "%.2f; texels within 1 of the specification's decode %u, of NVIDIA's %u (of %u)\n",
                what.c_str(), m.meshlets, tile, static_cast<long long>(m.base), bw, bh, bm, base.width, base.height,
                static_cast<long long>(m.metallic), mean_max, as_spec, as_nvidia, kSide * kSide);
    if (texel_max > 1) {
      const uint32_t x = worst % bw, y = worst / bw;
      std::printf("    the worst, off by %.2f, at mip texel (%u, %u): ours %u %u %u %u, the specification's %.2f %.2f "
                  "%.2f %.2f, NVIDIA's %.0f %.0f %.0f\n",
                  texel_max, x, y, worst_word & 255u, (worst_word >> 8) & 255u, (worst_word >> 16) & 255u,
                  worst_word >> 24, worst_spec[0], worst_spec[1], worst_spec[2], worst_spec[3], worst_nvidia[0],
                  worst_nvidia[1], worst_nvidia[2]);
    }
  }
  std::printf("tiles against their sources: %u checked; means off by at most %.2f; texels off both decodes by at "
              "most %.0f; within 1 of the specification's %llu, of NVIDIA's %llu (of %u)\n",
              tiles_checked, worst_mean, worst_texel, static_cast<unsigned long long>(texels_spec),
              static_cast<unsigned long long>(texels_nvidia), tiles_checked * kSide * kSide);

  // Primary rays from the camera through the last check's TLAS.
  D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0,
                                   D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&range)};
  for (UINT i = 3; i <= 8; ++i) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(ff7rt::compute::RootConstants(0, 99, 6));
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
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetDescriptorHeaps(1, &heap);
    list->SetComputeRootSignature(root);
    list->SetPipelineState(pso);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(5, manager.albedo_records()->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(6, manager.albedo()->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(7, out->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(8, frames.view->GetGPUVirtualAddress());
    uint32_t constants[6] = {width};
    manager.AlphaLimits(constants + 1);
    constants[4] = manager.albedo_tiles();
    constants[5] = traced.instances;
    list->SetComputeRoot32BitConstants(9, 6, constants, 0);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  });
  const std::vector<uint32_t> probe = gpu.ReadArray<uint32_t>(out, size_t{width} * height * 4);
  float rect[4];  // min x, y; size x, y
  memcpy(rect, frames.view_bytes.data() + FF7RT_VIEW_RECT_MIN, 8);
  memcpy(rect + 2, frames.view_bytes.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE, 8);
  const uint32_t rx = static_cast<uint32_t>(rect[0]), ry = static_cast<uint32_t>(rect[1]);
  const uint32_t rw = std::min(static_cast<uint32_t>(rect[2]), width - rx),
                 rh = std::min(static_cast<uint32_t>(rect[3]), height - ry);
  std::vector<float> per_texel, per_material, picture;
  uint32_t no_hit = 0, neutral = 0;
  if (!image.empty()) picture.reserve(size_t{rw} * rh * 7);
  for (uint32_t y = 0; y < rh; ++y)
    for (uint32_t x = 0; x < rw; ++x) {
      const uint32_t* p = probe.data() + (size_t{y} * width + x) * 4;
      const size_t g = (size_t{ry + y} * width + rx + x) * 4;
      const float metal = gbuffer_b[g + 2] / 255.0f;
      const float game_albedo[3] = {FromSrgb(gbuffer_c[g + 2] / 255.0f) * (1 - metal),
                                    FromSrgb(gbuffer_c[g + 1] / 255.0f) * (1 - metal),
                                    FromSrgb(gbuffer_c[g] / 255.0f) * (1 - metal)};
      float ours[3];
      memcpy(ours, p, 12);
      if (!image.empty()) {
        picture.insert(picture.end(), ours, ours + 3);
        picture.insert(picture.end(), game_albedo, game_albedo + 3);
        float code;
        memcpy(&code, &p[3], 4);
        picture.push_back(code);
      }
      if (p[3] == 0) {
        ++no_hit;
        continue;
      }
      if (p[3] == 1) {
        ++neutral;
        continue;
      }
      const uint32_t tile = p[3] - 2;
      float d_texel = 0, d_material = 0;
      for (int k = 0; k < 3; ++k) {
        d_texel = std::max(d_texel, std::fabs(ours[k] - game_albedo[k]));
        const auto it = tile_mean_linear[k].find(tile);
        d_material = std::max(d_material, std::fabs((it == tile_mean_linear[k].end() ? 0.35f : it->second) -
                                                    game_albedo[k]));
      }
      per_texel.push_back(d_texel);
      per_material.push_back(d_material);
    }
  const size_t hits = per_texel.size() + neutral;
  const float median = Quantile(per_texel, 0.5f), p90 = Quantile(per_texel, 0.9f);
  const float median_material = Quantile(per_material, 0.5f), p90_material = Quantile(per_material, 0.9f);
  std::printf("primary rays: %u x %u pixels, %zu environment hits (%u not), %zu with their tile (%.2f%%), %u the "
              "neutral grey\n",
              rw, rh, hits, no_hit, per_texel.size(), hits == 0 ? 0.0 : 100.0 * per_texel.size() / hits, neutral);
  std::printf("  our albedo against the G-buffer's (largest channel difference): median %.4f, 90th percentile %.4f; "
              "each material's mean colour in its place: median %.4f, 90th percentile %.4f\n",
              median, p90, median_material, p90_material);
  check(hits >= 1000, "only " + std::to_string(hits) + " environment hits");
  check(per_texel.size() * 100 >= hits * 99, "coverage below 99%");
  check(median <= 0.02f && p90 <= 0.08f, "our albedo off the G-buffer's");
  check(median < median_material && p90 < p90_material, "the texels no nearer the G-buffer than the materials' means");
  if (!image.empty()) {
    std::ofstream file(image, std::ios::binary);
    const uint32_t size[2] = {rw, rh};
    file.write(reinterpret_cast<const char*>(size), 8);
    file.write(reinterpret_cast<const char*>(picture.data()), picture.size() * 4);
  }

  // The pool over later rounds: a group seen goes on getting a round every so often (Manager::RoundDue), which claims
  // nothing new; each round's unclaimed tiles go back to the pool after the quarantine, so the tiles in use stay the
  // groups' own.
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
  for (int i = 0; i < 400; ++i) frames.Run();
  const uint64_t later_rounds = manager.stats().albedo_rounds - rounds_before;
  std::printf("the pool after %llu later rounds (400 frames): %u tiles in use, the groups hold %zu (%zu before)\n",
              static_cast<unsigned long long>(later_rounds), manager.albedo_tiles_in_use(), held_tiles(), held_before);
  check(later_rounds >= 4, "only " + std::to_string(later_rounds) + " later rounds");
  check(held_tiles() == held_before && manager.albedo_tiles_in_use() == held_before,
        "the pool's tiles in use are not the groups' own");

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
