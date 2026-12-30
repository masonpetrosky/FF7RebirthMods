// Offline test of the characters' sections that a second texture cuts out: fur, whose cards the mask leaves whole, and
// cloth of the same material (src/geometry/draw_pipelines.hpp, CutOut; src/lighting/alpha.hlsli, kAlphaStrands). On six
// draws of the Chapter 12 cabin (tools/rdc/export_strands.sh): Red XIII's coat, head and a tuft, a tuft of Cait Sith's
// moogle, Vincent's cloak, whose atlas is plain white, and the moogle's body, which its mask alone cuts out.
//   1. Through the capture, a ray across a card stops where the game's whole opacity keeps the point, by the CPU's
//      reading of the three textures at the two UVs, and passes where not. (With the mask alone the cards were solid:
//      Red XIII's coat turned black in patches in every mode, 2026-12-25.) The same once the clothes among them are
//      parted into whole and torn triangles (capture_internal.hpp, CutOutSection), frame after frame refit.
//   2. Draws that do not name the second texture (another pass's shader, or descriptors not found): alone, the mask
//      cuts the section out; once one of the section's draws has named it, all of them have its holes, those that do
//      not name it too, and nothing is built anew for that every frame.
//   3. New sections, one a frame: the three slots of each are given back, and there is room for every one.
//   4. Which skinned meshes are people and creatures, the only ones a light from beyond the set stops at
//      (draws::kBodies): none of these while nothing says so, then the mesh with a section that is drawn as a body's,
//      all of it, and in the frames after too, when only shadow passes draw it or its other section alone is drawn.
// strands_test <draws reference folder> [--gbv]
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "cut_outs.hpp"
#include "fake_draws.hpp"
#include "geometry/draws.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "ray_passes.hpp"

namespace {

using namespace ff7rt;
using test::DrawFrames;
using test::FakeDraw;
using test::FakeDraws;

// Rays 0.08 mm long across a draw's triangles where its textures are clear: by the whole opacity, and those at the
// points that the mask alone would keep and the strands' atlas does not.
struct FurRays {
  test::CrossingRays all, between;
  uint32_t points = 0;  // looked at, of the triangles large enough
};
FurRays Across(const FakeDraws& fake, const FakeDraw& d) {
  constexpr double kAhead = 0.004;
  FurRays out;
  const test::MaskGrid mask(d.mask, d.mask_width, d.mask_height);
  const bool strands = d.strands_at != draws::kNoStrands;
  const test::MaskGrid where = strands ? test::MaskGrid(d.where, d.where_width, d.where_height) : mask,
                       atlas = strands ? test::MaskGrid(d.atlas, d.atlas_width, d.atlas_height) : mask;
  for (uint32_t t = 0; t < d.triangles(); ++t) {
    double corner[3][4] = {};  // the first UVs and the strands'
    for (uint32_t k = 0; k < 3; ++k) {
      const size_t at = 3 * size_t{t} + k;
      const uint32_t index =
          d.index_stride == 2 ? test::At<uint16_t>(d.idx, 2 * at) : test::At<uint32_t>(d.idx, 4 * at);
      const size_t vertex = (size_t{index} + static_cast<size_t>(d.base_vertex)) * d.uv_stride;
      for (int c = 0; c < (strands ? 4 : 2); ++c)
        corner[k][c] = test::HalfOf(test::At<uint16_t>(d.uv, vertex + (c < 2 ? 0 : d.strands_at) + 2 * size_t(c & 1)));
    }
    const std::array<test::Vec3, 3> p = test::TriangleOf(fake, d, t);
    for (const auto& [u, v] : test::kCrossAt) {
      double uv[4];
      for (int c = 0; c < 4; ++c) uv[c] = corner[0][c] * (1 - u - v) + corner[1][c] * u + corner[2][c] * v;
      const int by_mask = mask.At(uv[0], uv[1]);
      const int there = strands ? where.At(uv[0], uv[1]) : 0, lock = strands ? atlas.At(uv[2], uv[3]) : 1;
      ++out.points;
      if (by_mask == 0 || (by_mask == 1 && there == 1 && lock == 0)) {
        if (out.all.Add(p, u, v, kAhead, false) && by_mask == 1) out.between.Add(p, u, v, kAhead, false);
      } else if (by_mask == 1 && (there == 0 || lock == 1)) {
        out.all.Add(p, u, v, kAhead, true);
      }
    }
  }
  return out;
}

bool Start(test::Gpu& gpu, test::Checks& check, capture::Manager* manager) {
  capture::Settings settings;
  settings.copies_mb = settings.work_mb = 32;
  settings.scratch_mb = 128;
  settings.soup_mb = 256;
  settings.blas_mb = 512;
  settings.spike_checks = false;
  std::string error;
  if (manager->Initialize(gpu.device, settings, &error)) return true;
  check(false, "manager: " + error);
  return false;
}

std::vector<capture::DrawRecord> Records(const FakeDraws& fake, bool named, uint64_t other_mesh = 0) {
  std::vector<capture::DrawRecord> records;
  for (const FakeDraw& d : fake.draws) {
    records.push_back(fake.Record(d));
    if (!named) records.back().strands = {};
    records.back().section ^= other_mesh;
  }
  return records;
}

void Capture(test::Gpu& gpu, test::Checks& check, FakeDraws& fake) {
  std::vector<FurRays> rays;
  for (const FakeDraw& d : fake.draws) rays.push_back(Across(fake, d));
  const auto name = [&](size_t i) { return "draw " + std::to_string(fake.draws[i].eid); };
  // (Cards lie on one another: some have another right behind their holes.)
  constexpr uint32_t kLeastPassed = 95;
  capture::Manager manager;
  if (!Start(gpu, check, &manager)) return;
  gpu.describe = [&](D3D12_GPU_VIRTUAL_ADDRESS va) { return manager.DescribeAddress(va); };
  DrawFrames frames(gpu, check, fake, manager);

  // 1. As the game draws them.
  const std::vector<capture::DrawRecord> named = Records(fake, true);
  for (int i = 0; i < 4; ++i) frames.Run(named);
  for (size_t i = 0; i < fake.draws.size(); ++i) {
    const FakeDraw& d = fake.draws[i];
    const DrawFrames::Seen seen = frames.Trace(named, rays[i].all);
    std::printf("draw %u (%u triangles): %s, %zu of them the strands' alone (of %u points)\n", d.eid, d.triangles(),
                seen.Text().c_str(), rays[i].between.kept.size(), rays[i].points);
    check(seen.Right(kLeastPassed), name(i) + ": " + seen.Text());
  }
  size_t between = 0;
  for (const FurRays& r : rays) between += r.between.kept.size();
  check(between > 10000, "only " + std::to_string(between) + " points in holes of the second texture alone");
  for (int i = 0; i < 24; ++i) frames.Run(named);
  const capture::Manager::Stats parted = manager.stats();
  std::printf("clothes parted into whole and torn triangles %llu times, solid %llu times\n",
              static_cast<unsigned long long>(parted.draws_split), static_cast<unsigned long long>(parted.draws_whole));
  check(parted.draws_split + parted.draws_whole > 0, "no clothes were parted or found solid");
  for (size_t i = 0; i < fake.draws.size(); ++i) {
    const DrawFrames::Seen seen = frames.Trace(named, rays[i].all);
    check(seen.Right(kLeastPassed), name(i) + ", parted: " + seen.Text());
  }

  // 2. The same as other meshes, first by draws that do not name the strands, then by ones that do, then not again.
  const std::vector<capture::DrawRecord> with = Records(fake, true, 0x5BD1E9955BD1E995ull),
                                         without = Records(fake, false, 0x5BD1E9955BD1E995ull);
  for (int i = 0; i < 4; ++i) frames.Run(without);
  uint32_t solid = 0, holes = 0;
  for (const FurRays& r : rays) {
    if (r.between.kept.empty()) continue;
    const DrawFrames::Seen seen = frames.Trace(without, r.between);
    solid += seen.holes - seen.passed;
    holes += seen.holes;
  }
  check(solid == holes, "unnamed: " + std::to_string(holes - solid) + " of " + std::to_string(holes) + " are holes");
  for (int i = 0; i < 3; ++i) frames.Run(with);
  uint64_t built = 0;
  for (const auto* records : {&with, &without}) {
    const uint64_t before = manager.stats().characters_built;
    for (int i = 0; i < 20; ++i) frames.Run(*records);
    built += manager.stats().characters_built - before;
    for (size_t i = 0; i < fake.draws.size(); ++i) {
      const DrawFrames::Seen seen = frames.Trace(*records, rays[i].all);
      check(seen.Right(kLeastPassed), name(i) + (records == &with ? ", named" : ", named before") + ": " + seen.Text());
    }
  }
  std::printf(
      "draws that do not name the second texture: solid between the strands (%u rays) until one of the "
      "section's does; %llu characters built in the 52 frames after\n",
      holes, static_cast<unsigned long long>(built));
  check(built <= 6, std::to_string(built) + " characters built with nothing changed but which draw names what");

  // 3. New sections, one character of one a frame, each drawn for three frames.
  constexpr int kNew = 400;
  const auto fur = std::max_element(fake.draws.begin(), fake.draws.end(), [](const FakeDraw& a, const FakeDraw& b) {
    const bool sa = a.strands_at != draws::kNoStrands, sb = b.strands_at != draws::kNoStrands;
    return sa != sb ? sb : a.triangles() > b.triangles();  // the smallest with strands
  });
  std::vector<capture::DrawRecord> with_new = named;
  for (int i = 0; i < kNew; ++i) {
    capture::DrawRecord r = fake.Record(*fur);
    r.section ^= 0x9E3779B97F4A7C15ull * (uint64_t(i) + 1);
    with_new.push_back(r);
    if (with_new.size() > named.size() + 3) with_new.erase(with_new.begin() + static_cast<ptrdiff_t>(named.size()));
    frames.Run(with_new);
  }
  const capture::Manager::Stats st = manager.stats();
  std::printf("%d new sections with strands, one a frame: masks copied %llu, sections given back %llu, no room %llu\n",
              kNew, static_cast<unsigned long long>(st.draw_masks_copied),
              static_cast<unsigned long long>(st.draw_masks_dropped),
              static_cast<unsigned long long>(st.draw_masks_no_room));
  check(st.draw_masks_no_room == 0 && st.draw_masks_dropped > 0, "the new sections' masks had no room or stayed");
  for (size_t i = 0; i < fake.draws.size(); ++i) {
    const DrawFrames::Seen seen = frames.Trace(named, rays[i].all);
    check(seen.Right(kLeastPassed), name(i) + " after the new sections: " + seen.Text());
  }

  // 4. The moogle's body and tuft as one mesh (one Primitive buffer), at first with nothing said of any draw, then with
  // the tuft drawn as a body's.
  const auto draw_of = [&](uint32_t eid) {
    for (size_t i = 0; i < fake.draws.size(); ++i)
      if (fake.draws[i].eid == eid) return i;
    check(false, "no draw " + std::to_string(eid));
    return size_t{0};
  };
  const size_t trunk = draw_of(6936), tuft = draw_of(6942);
  std::vector<capture::DrawRecord> unsaid = Records(fake, true, 0x2545F4914F6CDD1Dull);
  unsaid[tuft].primitive = unsaid[trunk].primitive;
  for (capture::DrawRecord& r : unsaid) r.body = false;
  std::vector<capture::DrawRecord> said = unsaid, shadows = unsaid, alone = {unsaid[trunk]};
  said[tuft].body = true;
  for (capture::DrawRecord& r : shadows) r.cut = capture::DrawRecord::Cut::kUnsaid, r.shadow = true;
  // How many of the draws' kept points stop a ray that asks for bodies: of the moogle's, and of the others'.
  const auto stopped = [&](const char* what, const std::vector<capture::DrawRecord>& records, bool living) {
    for (int i = 0; i < 3; ++i) frames.Run(records);
    for (size_t i = 0; i < fake.draws.size(); ++i) {
      if (records.size() == 1 && i != trunk) continue;
      const bool body = living && (i == trunk || i == tuft);
      const DrawFrames::Seen casts = frames.Trace(records, rays[i].all, draws::kCasters),
                             seen = frames.Trace(records, rays[i].all, draws::kBodies);
      check(casts.stopped == casts.kept && casts.kept != 0, name(i) + ", " + what + ": casts no whole shadow");
      check(seen.stopped == (body ? seen.kept : 0), name(i) + ", " + what + ": " + std::to_string(seen.stopped) +
                                                        " of " + std::to_string(seen.kept) +
                                                        " rays that ask for bodies stopped");
    }
  };
  stopped("nothing said", unsaid, false);
  stopped("the tuft a body's", said, true);
  stopped("by shadow passes alone", shadows, true);
  stopped("its body alone", alone, true);
  stopped("nothing said again", unsaid, true);
  std::printf("a light from beyond the set stops at the mesh with a section of a body's, at all of it, at no other\n");
  gpu.describe = nullptr;
  manager.Shutdown();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: strands_test <draws reference folder> [--gbv]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  const bool gbv = argc > 2 && std::string(argv[2]) == "--gbv";
  test::Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  if (!test::InitializeRayPasses(gpu.device, &error)) {
    std::printf("initialize: %s\n", error.c_str());
    gpu.DebugErrors();
    return 2;
  }
  test::Checks check;
  UINT64 errors = 0;
  {
    FakeDraws fake;
    if (!fake.Load(gpu, argv[1], &error)) {
      std::printf("%s\n", error.c_str());
      return 2;
    }
    for (const FakeDraw& d : fake.draws)
      if (!d.masked() || !d.skinned()) {
        std::printf("draw %u is no cut-out section of a character\n", d.eid);
        return 2;
      }
    Capture(gpu, check, fake);
    errors = gpu.DebugErrors();
  }
  test::ShutdownRayPasses();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
