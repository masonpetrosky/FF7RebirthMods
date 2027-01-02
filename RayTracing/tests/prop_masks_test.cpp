// Offline test of the props the game cuts out by a mask (a truss, a railing, a lattice). No vertex stream holds a
// prop's texture coordinates: its vertex shader fetches them for itself, so the add-on fetches them the same way at the
// close of the list that drew it (src/geometry/draw_geometry.hlsl, StageUvs; src/capture/capture_draws.cpp). On the
// cut-out draws of a frame of Costa del Sol (tools/rdc/export_cut_props.sh: a prop of 3,700 triangles with a mask of
// 512 x 512, and one of 2,372 whose mask keeps everything), drawn as the game draws them:
//   1. The passes alone: every triangle's UVs in the soup are the TEXCOORD0 the game's vertex shader wrote
//   (RenderDoc's),
//      less a whole number each way that is one for the triangle's three corners and leaves its middle near 0. A slot
//      whose list has not run (without its stamp) gives zeros, and says so in the counters.
//   2. Through the capture: solid at first, cut out within a few frames, its soup and mask right, and rays through its
//      triangles go through where the game's mask has a hole (the CPU's reading of the texture) and stop where not.
//   3. When a section is due to be built again and the game's buffer holds other UVs by then, the new ones are taken,
//      also when the list that copied them never ran: solid for the few frames until they are there.
//   4. A level's worth of new cut-out sections, one a frame: their masks' slots are given back, there is room for every
//      one, and the props drawn all the while keep their holes.
//   5. Draws of one section in one batch that do not agree. One names no mask (another pass's pipeline, or descriptors
//      not found): the section is cut out all the same, and not built anew every frame. One has other triangles: it is
//      left out. Never two builds of a section in a batch: they hang the GPU (as the first frame's two draws of a prop
//      did here, while frames were counted from 0 and 0 meant never built).
//   6. A pool too small for all that is drawn: what stands in it stays through every section's turn to be built again.
//   7. A mesh drawn solid and once more cut out at the same place, as Chapter 10's sand is over its rock (frame 37644):
//      solid from the first frame on whichever of the two comes first, and the layer's instance left out of the scene.
//      The same layer at another place, with no solid one there, stays, with its holes.
// prop_masks_test <draws reference folder> [--gbv | --capture-frame]
// --capture-frame runs only parts 1 and 2, with the debug layer off. Capture part 2.
// For validation run the complete test with --gbv.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "capture_frame.hpp"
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
using test::HalfOf;

// The UVs of a triangle as the soup has them: three half2.
std::array<float, 6> SoupUvs(const std::vector<uint32_t>& soup, size_t triangle) {
  std::array<float, 6> uv;
  for (int c = 0; c < 3; ++c) {
    const uint32_t word = soup[3 * triangle + c];
    uv[2 * c] = HalfOf(word & 0xFFFF);
    uv[2 * c + 1] = HalfOf(word >> 16);
  }
  return uv;
}

// How many of a draw's triangles have other UVs in the soup (from its triangle `first`) than the game's vertex shader
// wrote, moved by `moved`: the same whole number each way off all three corners, their middle within half a repeat of
// 0.
uint32_t WrongUvs(const FakeDraw& d, const std::vector<uint32_t>& soup, size_t first, const std::array<float, 2>& moved,
                  double* worst) {
  uint32_t wrong = 0;
  for (uint32_t t = 0; t < d.triangles(); ++t) {
    const std::array<float, 6> got = SoupUvs(soup, first + t);
    double off = 0;
    for (int a = 0; a < 2; ++a) {
      const double whole = std::round(double(got[a]) - (d.texcoord[6 * size_t{t} + a] + moved[a]));
      double middle = 0;
      for (int c = 0; c < 3; ++c) {
        off = std::max(off, std::abs(got[2 * c + a] - (d.texcoord[6 * size_t{t} + 2 * c + a] + moved[a]) - whole));
        middle += got[2 * c + a] / 3;
      }
      if (std::abs(middle) > 0.51) off = std::max(off, std::abs(middle));
    }
    wrong += off > 1e-3;
    *worst = std::max(*worst, off);
  }
  return wrong;
}

// 1. The staging and geometry passes alone.
void Passes(test::Gpu& gpu, test::Checks& check, const FakeDraws& fake) {
  uint32_t triangles = 0, stage_bytes = 0;
  std::vector<uint32_t> first, slot;
  for (const FakeDraw& d : fake.draws) {
    first.push_back(triangles);
    slot.push_back(stage_bytes);
    triangles += d.triangles();
    stage_bytes += (draws::UvSlotBytes(d.triangles()) + 15) & ~15u;
  }
  ID3D12Resource* const soup = gpu.Uav(size_t{triangles} * 36);
  ID3D12Resource* const soup_uv = gpu.Uav(size_t{triangles} * 12, 0xCD);
  ID3D12Resource* const counters = gpu.Uav(fake.draws.size() * draws::kCounterBytes);
  ID3D12Resource* const staging = gpu.Uav(stage_bytes, 0xAB);
  const auto run = [&](uint32_t stamp) {  // the slots written with stamp 7 and read with `stamp`
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &fake.heap);
      draws::StageBatch batch;
      for (size_t i = 0; i < fake.draws.size(); ++i) {
        const capture::DrawRecord r = fake.Record(fake.draws[i]);
        draws::RecordStageUvsBatched(list, &batch, r.uv_fetch, r.geometry,
                                     {staging->GetGPUVirtualAddress(), slot[i], 0, 7});
      }
      compute::Transition(list, staging, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      draws::RecordClearCounters(list, counters->GetGPUVirtualAddress(), 0,
                                 static_cast<uint32_t>(fake.draws.size() * draws::kCounterBytes / 4));
      compute::UavBarrier(list);
      for (size_t i = 0; i < fake.draws.size(); ++i) {
        draws::Outputs out;
        out.soup = soup->GetGPUVirtualAddress();
        out.soup_uv = soup_uv->GetGPUVirtualAddress();
        out.soup_first = first[i];
        out.soup_triangles = triangles;
        out.counters = counters->GetGPUVirtualAddress();
        out.counters_offset = static_cast<uint32_t>(i * draws::kCounterBytes);
        draws::RecordGeometry(list, fake.Geometry(fake.draws[i]), out,
                              {staging->GetGPUVirtualAddress(), slot[i], 0, stamp, true}, true);
      }
    });
    return gpu.ReadArray<uint32_t>(counters, fake.draws.size() * draws::kCounterBytes / 4);
  };
  std::vector<uint32_t> counted = run(7);
  const std::vector<uint32_t> uvs = gpu.ReadArray<uint32_t>(soup_uv, size_t{triangles} * 3);
  for (size_t i = 0; i < fake.draws.size(); ++i) {
    double worst = 0;
    const uint32_t wrong = WrongUvs(fake.draws[i], uvs, first[i], {}, &worst);
    const uint32_t inactive = counted[i * draws::kCounterBytes / 4 + 2],
                   missed = counted[i * draws::kCounterBytes / 4 + 6];
    std::printf("draw %u: %u triangles, UVs at most %.2g off the game's vertex shader's\n", fake.draws[i].eid,
                fake.draws[i].triangles(), worst);
    check(wrong == 0 && inactive == 0 && missed == 0,
          "draw " + std::to_string(fake.draws[i].eid) + ": " + std::to_string(wrong) + " triangles with other UVs, " +
              std::to_string(inactive) + " inactive, slot missed " + std::to_string(missed));
  }
  counted = run(8);
  const std::vector<uint32_t> none = gpu.ReadArray<uint32_t>(soup_uv, size_t{triangles} * 3);
  uint32_t left = 0, told = 0;
  for (const uint32_t word : none) left += word != 0;
  for (size_t i = 0; i < fake.draws.size(); ++i) told += counted[i * draws::kCounterBytes / 4 + 6];
  check(left == 0 && told == fake.draws.size(), "slots without their stamp: " + std::to_string(left) +
                                                    " words of the soup not 0, told by " + std::to_string(told));
  for (ID3D12Resource* r : {soup, soup_uv, counters, staging}) compute::Release(r);
}

// Rays 4 mm long across a draw's triangles, at points of theirs where the mask is clear, the UVs moved by `moved`.
test::CrossingRays Across(const FakeDraws& fake, const FakeDraw& d, const std::array<float, 2>& moved) {
  test::CrossingRays out;
  const test::MaskGrid mask(d.mask, d.mask_width, d.mask_height);
  for (uint32_t t = 0; t < d.triangles(); ++t) {
    const std::array<test::Vec3, 3> p = test::TriangleOf(fake, d, t);
    for (const auto& [u, v] : test::kCrossAt) {
      double uv[2];
      for (int a = 0; a < 2; ++a) {
        const float* c = &d.texcoord[6 * size_t{t} + a];
        uv[a] = c[0] * (1 - u - v) + c[2] * u + c[4] * v + moved[a];
      }
      const int keeps = mask.At(uv[0], uv[1]);
      if (keeps >= 0) out.Add(p, u, v, 0.2, keeps != 0);
    }
  }
  return out;
}

// By how much Capture moves the UVs in the game's buffer, which stay so after it. Exact in the halves.
constexpr std::array<float, 2> kMoved = {0.25f, 0.5f};

void Capture(test::Gpu& gpu, test::Checks& check, FakeDraws& fake, bool capture_frame) {
  capture::Manager manager;
  capture::Settings settings;
  settings.copies_mb = settings.work_mb = settings.scratch_mb = 32;
  settings.soup_mb = 256;
  settings.blas_mb = 512;
  settings.spike_checks = false;
  std::string error;
  if (!manager.Initialize(gpu.device, settings, &error)) {
    check(false, "manager: " + error);
    return;
  }
  gpu.describe = [&](D3D12_GPU_VIRTUAL_ADDRESS va) { return manager.DescribeAddress(va); };
  DrawFrames frames(gpu, check, fake, manager);
  // The draw of each section (a prop drawn in two passes is one section), and those with holes first.
  std::vector<const FakeDraw*> props;
  for (const FakeDraw& d : fake.draws)
    if (std::none_of(props.begin(), props.end(),
                     [&](const FakeDraw* p) { return FakeDraws::Section(*p) == FakeDraws::Section(d); }))
      props.push_back(&d);
  std::vector<capture::DrawRecord> records;
  for (const FakeDraw& d : fake.draws) records.push_back(fake.Record(d));
  const auto cut_out = [&](const FakeDraw& d) {
    capture::Manager::PropView v;
    return manager.PropOf(FakeDraws::Section(d), &v) && !v.opaque && v.uvs;
  };
  const auto all_cut_out = [&] {
    return std::all_of(props.begin(), props.end(), [&](const FakeDraw* d) { return cut_out(*d); });
  };
  const auto until = [&](const std::function<bool()>& done, int most, bool closed_only) {
    int n = 0;
    while (n < most && !done()) frames.Run(records, closed_only), ++n;
    return n;
  };
  const auto check_soup = [&](const FakeDraw& d, const std::array<float, 2>& moved, const char* when) {
    capture::Manager::PropView v;
    if (!manager.PropOf(FakeDraws::Section(d), &v)) return;
    const std::vector<uint8_t> bytes =
        gpu.Read(manager.soup_uv(), size_t{v.triangles} * 12, uint64_t{v.soup_first} * 12);
    std::vector<uint32_t> words(bytes.size() / 4);
    memcpy(words.data(), bytes.data(), bytes.size());
    double worst = 0;
    const uint32_t wrong = v.triangles == d.triangles() ? WrongUvs(d, words, 0, moved, &worst) : d.triangles();
    check(wrong == 0, std::string(when) + ": prop " + std::to_string(d.eid) + " has " + std::to_string(wrong) +
                          " triangles with other UVs (at most " + std::to_string(worst) + " off)");
  };

  // 2. Solid at first, then cut out.
  std::vector<test::CrossingRays> rays;
  for (const FakeDraw* d : props) rays.push_back(Across(fake, *d, {}));
  test::CaptureFrame frame;
  if (capture_frame) check(frame.Begin(gpu), "frame capture start");
  const int warm = until(all_cut_out, 60, false);
  check(all_cut_out() && warm <= 20, "the props are cut out after " + std::to_string(warm) + " frames");
  for (size_t i = 0; i < props.size(); ++i) {
    check_soup(*props[i], {}, "built");
    const DrawFrames::Seen seen = frames.Trace(records, rays[i]);
    std::printf("prop %u (%u triangles), cut out after %d frames: %s\n", props[i]->eid, props[i]->triangles(), warm,
                seen.Text().c_str());
    check(seen.Right(), "prop " + std::to_string(props[i]->eid) + ": " + seen.Text());
  }
  check(manager.stats().prop_uvs_missed == 0, "slots of UVs missed with every list submitted");
  if (capture_frame) {
    check(frame.End(), "frame capture end");
    gpu.describe = {};
    manager.Shutdown();
    return;
  }

  // 3. Other UVs in the game's buffer: the prop's are taken anew when its section is due, although the list that copied
  // them never ran.
  const std::array<float, 2> moved = kMoved;
  for (FakeDraw& d : fake.draws) {
    if (d.fetch_format != DXGI_FORMAT_R16G16_FLOAT) continue;
    std::vector<uint32_t> words(d.fetch.size() / 4);
    memcpy(words.data(), d.fetch.data(), words.size() * 4);
    const auto half = [](float f) {  // of a value a half holds or nearly
      if (f == 0) return 0u;
      int exponent = 0;
      const float mantissa = std::frexp(std::abs(f), &exponent);
      const uint32_t sign = f < 0 ? 0x8000u : 0u;
      if (exponent < -13) return sign;
      const uint32_t bits = static_cast<uint32_t>(std::lround(mantissa * 2048)) - 1024;
      return sign | (static_cast<uint32_t>(exponent + 14) * 1024 + bits);
    };
    for (uint32_t& w : words) w = half(HalfOf(w & 0xFFFF) + moved[0]) | half(HalfOf(w >> 16) + moved[1]) << 16;
    ID3D12Resource* const upload = gpu.Upload(words);
    gpu.Run(
        [&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(d.fetch_buf, 0, upload, 0, words.size() * 4); });
    upload->Release();
  }
  const uint64_t staged = manager.stats().prop_uvs_staged;
  const int due = until([&] { return manager.stats().prop_uvs_staged > staged; }, 1300, true);
  check(manager.stats().prop_uvs_staged >= staged + 2 && manager.stats().prop_uvs_missed == 0,
        "the submitted list must restage discarded UVs without reading an unwritten slot");
  const int again = until(all_cut_out, 60, false);
  check(all_cut_out() && again <= 20, "cut out again after " + std::to_string(again) + " frames");
  // Every prop's own refresh passed (they are spread over a period).
  std::vector<uint8_t> taken(props.size(), 0);
  int refresh = 0;
  for (; refresh < 1300 && std::count(taken.begin(), taken.end(), 0) != 0; ++refresh) {
    frames.Run(records);
    if (refresh % 50 != 49 && refresh != 0) continue;
    for (size_t i = 0; i < props.size(); ++i) {
      capture::Manager::PropView v;
      if (taken[i] != 0 || !cut_out(*props[i]) || !manager.PropOf(FakeDraws::Section(*props[i]), &v)) continue;
      const std::vector<uint8_t> bytes =
          gpu.Read(manager.soup_uv(), size_t{v.triangles} * 12, uint64_t{v.soup_first} * 12);
      std::vector<uint32_t> words(bytes.size() / 4);
      memcpy(words.data(), bytes.data(), bytes.size());
      double worst = 0;
      taken[i] = WrongUvs(*props[i], words, 0, moved, &worst) == 0;
    }
  }
  check(std::count(taken.begin(), taken.end(), 0) == 0, "a prop kept its old UVs past its refresh");
  std::printf(
      "other UVs in the game's buffer: restaged after a discarded list at %d frames, cut out again %d later, "
      "every prop's taken within %d more; %llu slots missed\n",
      due, again, refresh, static_cast<unsigned long long>(manager.stats().prop_uvs_missed));
  rays.clear();
  for (const FakeDraw* d : props) rays.push_back(Across(fake, *d, moved));
  for (size_t i = 0; i < props.size(); ++i) {
    const DrawFrames::Seen seen = frames.Trace(records, rays[i]);
    check(seen.Right(), "prop " + std::to_string(props[i]->eid) + " with other UVs: " + seen.Text());
  }

  // 4. A new cut-out section a frame, each drawn for three frames.
  constexpr int kNew = 700;
  std::vector<capture::DrawRecord> with_new = records;
  const size_t own = records.size();
  uint32_t never = 0;
  for (int i = 0; i < kNew; ++i) {
    capture::DrawRecord r = fake.Record(*props[i % props.size()]);
    r.section ^= 0x9E3779B97F4A7C15ull * (uint64_t(i) + 1);
    with_new.push_back(r);
    if (with_new.size() > own + 3) {
      capture::Manager::PropView v;
      never += !manager.PropOf(with_new[own].section, &v) || v.opaque;
      with_new.erase(with_new.begin() + static_cast<ptrdiff_t>(own));
    }
    frames.Run(with_new);
  }
  const capture::Manager::Stats st = manager.stats();
  std::printf(
      "%d new cut-out sections, one a frame: %u solid after three frames; masks copied %llu, given back %llu, "
      "no room %llu; UVs copied %llu\n",
      kNew, never, static_cast<unsigned long long>(st.draw_masks_copied),
      static_cast<unsigned long long>(st.draw_masks_dropped), static_cast<unsigned long long>(st.draw_masks_no_room),
      static_cast<unsigned long long>(st.prop_uvs_staged));
  check(st.draw_masks_no_room == 0 && st.draw_masks_dropped > 0 && never == 0,
        "new sections: no room for " + std::to_string(st.draw_masks_no_room) + " masks, " +
            std::to_string(st.draw_masks_dropped) + " given back, " + std::to_string(never) + " stayed solid");
  for (size_t i = 0; i < props.size(); ++i) {
    const DrawFrames::Seen seen = frames.Trace(records, rays[i]);
    check(cut_out(*props[i]) && seen.Right(),
          "prop " + std::to_string(props[i]->eid) + " after the new sections: " + seen.Text());
  }

  // 5. Draws of one section that do not agree, the one without a mask first; new sections, so built here.
  std::vector<capture::DrawRecord> apart, others;
  for (const FakeDraw* d : props) {
    capture::DrawRecord names = fake.Record(*d);
    names.section ^= 0x5BD1E9955BD1E995ull;
    capture::DrawRecord none = names;
    none.masked = false;
    none.mask = {};
    none.uv_fetch = {};
    capture::DrawRecord fewer = names;
    fewer.geometry.index_count -= 3;
    apart.push_back(none);
    apart.push_back(names);
    others.push_back(names);
    others.push_back(fewer);
  }
  constexpr int kFrames = 40;
  for (int i = 0; i < kFrames; ++i) frames.Run(apart);
  const capture::Manager::Stats after = manager.stats();
  const uint64_t built = after.sections_built - st.sections_built, lent = after.draws_mask_lent - st.draws_mask_lent;
  check(built <= 2 * props.size() && lent + 4 * props.size() >= kFrames * props.size(),
        "draws without their section's mask: " + std::to_string(built) + " builds in " + std::to_string(kFrames) +
            " frames, " + std::to_string(lent) + " cut out by the other draw's");
  for (size_t i = 0; i < props.size(); ++i) {
    const DrawFrames::Seen seen = frames.Trace(apart, rays[i]);
    check(seen.Right(), "prop " + std::to_string(props[i]->eid) + " with a draw that names no mask: " + seen.Text());
  }
  for (int i = 0; i < 10; ++i) frames.Run(others);
  check(manager.stats().sections_at_odds != 0, "no draw left out as built otherwise in its batch");
  std::printf("draws that do not agree: %llu builds in %d frames, %llu cut out by another draw's mask, %llu left out\n",
              static_cast<unsigned long long>(built), kFrames, static_cast<unsigned long long>(lent),
              static_cast<unsigned long long>(manager.stats().sections_at_odds));
  gpu.describe = nullptr;
  manager.Shutdown();
}

// 6. A pool that is full of BLASes: none has room to be built again beside itself, and each stays as it is.
void FullPool(test::Gpu& gpu, test::Checks& check, FakeDraws& fake) {
  capture::Manager manager;
  capture::Settings settings;
  settings.copies_mb = settings.work_mb = settings.scratch_mb = settings.soup_mb = 32;
  settings.blas_mb = 1;
  settings.spike_checks = false;
  std::string error;
  if (!manager.Initialize(gpu.device, settings, &error)) {
    check(false, "manager with a small pool: " + error);
    return;
  }
  DrawFrames frames(gpu, check, fake, manager);
  std::vector<capture::DrawRecord> records;
  for (int i = 0; i < 12; ++i) {
    capture::DrawRecord r = fake.Record(fake.draws.front());
    r.section ^= 0x9E3779B97F4A7C15ull * (uint64_t(i) + 1);
    records.push_back(r);
  }
  const auto taken = [&] {
    const uint64_t before = manager.stats().draws;
    frames.Run(records);
    return manager.stats().draws - before;
  };
  for (int i = 0; i < 300; ++i) taken();  // (solid at first, then cut out: the ranges go round until all are taken)
  const uint64_t stand = taken(), built = manager.stats().sections_built;
  uint64_t least = stand;
  for (int i = 0; i < 1300; ++i) least = std::min(least, taken());  // (every section's turn comes in 1,200)
  const capture::Manager::Stats st = manager.stats();
  std::printf(
      "a pool of 1 MB: %llu of %zu props stand in it, %llu at the least through their turns (%llu built again, "
      "no room %llu times)\n",
      static_cast<unsigned long long>(stand), records.size(), static_cast<unsigned long long>(least),
      static_cast<unsigned long long>(st.sections_built - built), static_cast<unsigned long long>(st.draws_no_room));
  check(stand > 0 && stand < records.size() && least >= stand, "a prop lost its BLAS for want of room for the next");
  manager.Shutdown();
}

// 7. A mesh drawn solid and once more cut out: two sections, DrawRecord::over names the first in the second. After
// Capture: the UVs in the game's buffer are moved.
void Layers(test::Gpu& gpu, test::Checks& check, FakeDraws& fake) {
  capture::Manager manager;
  capture::Settings settings;
  settings.copies_mb = settings.work_mb = settings.scratch_mb = settings.soup_mb = settings.blas_mb = 32;
  settings.spike_checks = false;
  std::string error;
  if (!manager.Initialize(gpu.device, settings, &error)) {
    check(false, "manager for the layers: " + error);
    return;
  }
  DrawFrames frames(gpu, check, fake, manager);
  // Of the draws the one with the most holes.
  const FakeDraw* most = &fake.draws.front();
  size_t most_holes = 0;
  for (const FakeDraw& d : fake.draws) {
    const test::CrossingRays rays = Across(fake, d, kMoved);
    const size_t holes = static_cast<size_t>(std::count(rays.kept.begin(), rays.kept.end(), uint8_t{0}));
    if (holes > most_holes) most_holes = holes, most = &d;
  }
  const FakeDraw& prop = *most;
  // Its places are its primitives'; elsewhere is where another primitive of the frame stands, 10 m off or more: of
  // those the nearest to the camera, where the short rays are exact.
  const std::array<double, 16> here = test::LocalToWorld(prop, fake.scene);
  const double pre_view[3] = {fake.view[312], fake.view[313], fake.view[314]};
  FakeDraw apart = prop;
  uint32_t elsewhere = 0;
  double nearest = 1e30;
  for (uint32_t id = 0; id < fake.scene.size() / (28 * 4); ++id) {
    apart.ids.assign(size_t{4} * prop.instance_count, 0);
    apart.id_stride = 4;
    for (uint32_t i = 0; i < prop.instance_count; ++i) memcpy(&apart.ids[4 * size_t{i}], &id, 4);
    const std::array<double, 16> m = test::LocalToWorld(apart, fake.scene);
    double off = 0, away = 0;
    bool rigid = std::abs(m[15] - 1) < 1e-6 || m[15] == 0;
    for (int r = 0; r < 3; ++r) {
      const double length = std::sqrt(m[4 * r] * m[4 * r] + m[4 * r + 1] * m[4 * r + 1] + m[4 * r + 2] * m[4 * r + 2]);
      rigid = rigid && length > 0.5 && length < 2;
      off += (m[12 + r] - here[12 + r]) * (m[12 + r] - here[12 + r]);
      away += (m[12 + r] + pre_view[r]) * (m[12 + r] + pre_view[r]);
    }
    if (rigid && off > 1000.0 * 1000.0 && away < nearest) nearest = away, elsewhere = id;
  }
  for (uint32_t i = 0; i < prop.instance_count; ++i) memcpy(&apart.ids[4 * size_t{i}], &elsewhere, 4);
  check(nearest < 1e10 && most_holes != 0, "no other place for a prop with holes in the reference");
  ID3D12Resource* const ids = gpu.Upload(apart.ids);
  // The game's three draws: the mesh solid, its layer over it, and the layer alone at the other place.
  capture::DrawRecord layer = fake.Record(prop);
  layer.section ^= 0x1B873593CC9E2D51ull;
  layer.over = layer.section ^ 0xD6E8FEB86659FD93ull;
  capture::DrawRecord solid = layer;
  solid.section = layer.over;
  solid.over = 0;
  solid.masked = false;
  solid.mask = {};
  solid.uv_fetch = {};
  capture::DrawRecord alone = layer, solid_there = solid;
  for (capture::DrawRecord* r : {&alone, &solid_there}) {
    r->ids = ids->GetGPUVirtualAddress();
    r->id_stride = 4;
    r->id_bytes = static_cast<uint32_t>(apart.ids.size());
  }
  test::CrossingRays all = Across(fake, prop, kMoved);
  std::fill(all.kept.begin(), all.kept.end(), uint8_t{1});
  const test::CrossingRays holes_there = Across(fake, apart, kMoved);
  // Which instances of the last frame's block of the draw ring are in the scene, in the records' order ("1" or "0").
  uint32_t ring = 0;
  const auto placed = [&](const std::vector<capture::DrawRecord>& records) {
    uint32_t n = 0;
    for (const capture::DrawRecord& r : records) n += r.instance_count;
    const std::vector<uint8_t> bytes = gpu.Read(manager.draw_ring(), size_t{n} * 64, uint64_t{ring - n} * 64);
    std::string in;
    for (uint32_t i = 0; i < n; ++i) {
      uint32_t words[16];
      memcpy(words, bytes.data() + size_t{i} * 64, 64);
      in += (words[12] >> 24) != 0 && (words[14] | words[15]) != 0 ? '1' : '0';
    }
    return in;
  };
  const auto trace = [&](const std::vector<capture::DrawRecord>& records, const test::CrossingRays& rays) {
    for (const capture::DrawRecord& r : records) ring += r.instance_count;
    return frames.Trace(records, rays);
  };
  const std::string on(prop.instance_count, '1'), off(prop.instance_count, '0');
  const struct {
    const char* what;
    std::vector<capture::DrawRecord> records;
    std::string in;
  } orders[] = {{"the layer first", {layer, solid}, off + on},
                {"the solid one first", {solid, layer}, on + off},
                {"another solid one before it", {solid_there, solid, layer}, on + on + off}};
  for (const auto& order : orders) {
    test::DrawFrames::Seen worst;
    int wrong = 0;
    for (int i = 0; i < 12; ++i) {
      const DrawFrames::Seen seen = trace(order.records, all);
      const std::string in = placed(order.records);
      if (i == 0 || !seen.Right()) worst = seen;
      wrong += !seen.Right() || in != order.in;
    }
    std::printf("a mesh drawn solid and cut out, %s: %u of %u rays stopped, instances in the scene %s\n", order.what,
                worst.stopped, worst.kept, placed(order.records).c_str());
    check(wrong == 0, std::string("a mesh drawn solid and cut out, ") + order.what + ": wrong in " +
                          std::to_string(wrong) + " of 12 frames; " + worst.Text());
  }
  const std::vector<capture::DrawRecord> two = {solid, alone};
  for (int i = 0; i < 12; ++i) trace(two, all);
  const DrawFrames::Seen here_seen = trace(two, all);
  const DrawFrames::Seen there_seen = trace(two, holes_there);
  std::printf("the layer at another place, %.0f m from the camera: there %s; the solid one stops %u of %u\n",
              std::sqrt(nearest) / 100, there_seen.Text().c_str(), here_seen.stopped, here_seen.kept);
  check(here_seen.Right() && there_seen.Right() && placed(two) == on + on,
        "the layer at another place: there " + there_seen.Text() + ", in the scene " + placed(two));
  check(manager.stats().draws_layers != 0 && manager.stats().sections_at_odds == 0,
        "layers told " + std::to_string(manager.stats().draws_layers) + ", at odds " +
            std::to_string(manager.stats().sections_at_odds));
  ids->Release();
  manager.Shutdown();
}

}  // namespace

int main(int argc, char** argv) {
  const bool capture_frame = argc == 3 && std::string(argv[2]) == "--capture-frame";
  const bool gbv = argc == 3 && std::string(argv[2]) == "--gbv";
  if (argc != 2 && !gbv && !capture_frame) {
    std::printf("usage: prop_masks_test <draws reference folder> [--gbv | --capture-frame]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  test::Gpu gpu;
  if (!gpu.Init(gbv, !capture_frame)) return 2;
  std::string error;
  if (!draws::Initialize(gpu.device, &error) || !test::InitializeRayPasses(gpu.device, &error)) {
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
      if (!d.masked() || d.skinned() || d.texcoord.size() != size_t{d.index_count} * 2) {
        std::printf("draw %u is no cut-out prop with its vertex shader's TEXCOORD0\n", d.eid);
        return 2;
      }
    Passes(gpu, check, fake);
    draws::Shutdown();  // the manager has its own
    Capture(gpu, check, fake, capture_frame);
    if (!capture_frame) {
      FullPool(gpu, check, fake);
      Layers(gpu, check, fake);
    }
    errors = gpu.DebugErrors();
  }
  test::ShutdownRayPasses();
  const bool pass = check.wrong == 0 && errors == 0;
  if (capture_frame)
    std::printf("capture workload only (parts 1 and 2, debug layer off): %s\n", pass ? "PASS" : "FAIL");
  else
    std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
                gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
