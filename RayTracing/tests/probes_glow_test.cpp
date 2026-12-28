// Stage 7 item 6 (docs/plan.md): the glow lights' census (probes_test --glow --glow-census): what glow.hlsl's find
// finds in this scene and the pieces it cuts each glowing prop into, against the prop measured on the CPU from the
// scene's own triangles: the pieces' area against the prop's, and what the pieces show toward each of 64 directions
// (glow::Shows, summed) against what the prop's front faces show (their projected area: what the tests' reference,
// path_trace.hlsli's PathGlow, sees of it) and its silhouette (seen from both sides).
// FF7RT_GLOW_DUMP=<file>: each glowing prop's world triangles (uint32 found index, section slot, corners; float3
// corners), for a look at their shapes.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "glow.hpp"
#include "probes_test.hpp"

namespace ff7rt::probes_test {

namespace {

struct V3 {
  double x = 0, y = 0, z = 0;
};

// An environment variable's value, empty where it is not set (_dupenv_s: MSVC deprecates getenv).
std::string EnvValue(const char* name) {
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return {};
  std::string out(value);
  free(value);
  return out;
}
V3 operator-(V3 a, V3 b) {
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}
double Dot(V3 a, V3 b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}
V3 Cross(V3 a, V3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double Length(V3 a) {
  return std::sqrt(Dot(a, a));
}

// The area the triangles (world, three corners each) cover seen along `dir`: their projections onto the plane across
// it rasterized on a g x g grid over the disc of radius r round `centre`.
double Silhouette(const std::vector<V3>& corners, V3 centre, double r, V3 dir, int g, std::vector<uint8_t>* grid) {
  V3 u = std::abs(dir.x) < 0.9 ? Cross(dir, V3{1, 0, 0}) : Cross(dir, V3{0, 1, 0});
  u = {u.x / Length(u), u.y / Length(u), u.z / Length(u)};
  const V3 v = Cross(dir, u);
  grid->assign(size_t(g) * g, 0);
  const double cell = 2 * r / g, inv = 1 / cell;
  for (size_t t = 0; t + 2 < corners.size(); t += 3) {
    double px[3], py[3];
    for (int k = 0; k < 3; ++k) {
      const V3 p = corners[t + k] - centre;
      px[k] = (Dot(p, u) + r) * inv;
      py[k] = (Dot(p, v) + r) * inv;
    }
    const auto mark = [&](double x, double y) {
      const int ix = std::clamp(static_cast<int>(x), 0, g - 1), iy = std::clamp(static_cast<int>(y), 0, g - 1);
      (*grid)[size_t(iy) * g + ix] = 1;
    };
    mark((px[0] + px[1] + px[2]) / 3, (py[0] + py[1] + py[2]) / 3);  // a triangle smaller than a cell
    const double area2 = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
    if (std::abs(area2) < 1e-12) continue;
    const double sign = area2 > 0 ? 1 : -1;
    const int x0 = std::max(0, static_cast<int>(std::floor(std::min({px[0], px[1], px[2]}))));
    const int x1 = std::min(g - 1, static_cast<int>(std::floor(std::max({px[0], px[1], px[2]}))));
    const int y0 = std::max(0, static_cast<int>(std::floor(std::min({py[0], py[1], py[2]}))));
    const int y1 = std::min(g - 1, static_cast<int>(std::floor(std::max({py[0], py[1], py[2]}))));
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) {
        const double cx = x + 0.5, cy = y + 0.5;
        bool inside = true;
        for (int k = 0; k < 3 && inside; ++k) {
          const int a = k, b = (k + 1) % 3;
          inside = sign * ((px[b] - px[a]) * (cy - py[a]) - (py[b] - py[a]) * (cx - px[a])) >= 0;
        }
        if (inside) (*grid)[size_t(y) * g + x] = 1;
      }
  }
  size_t covered = 0;
  for (uint8_t c : *grid) covered += c;
  return static_cast<double>(covered) * cell * cell;
}

}  // namespace

void GlowCensus(ff7rt::test::Gpu& gpu, ff7rt::test::GiScene& scene, ff7rt::test::Checks& check,
                const ff7rt::gi::LightInputs& in, const float pre[3]) {
  std::string error;
  if (!glow::Initialize(gpu.device, &error)) {
    check(false, "--glow-census: " + error);
    return;
  }
  capture::Manager& manager = scene.kalm.manager;
  glow::FindInputs f;
  f.instances = manager.instances()->GetGPUVirtualAddress() + manager.instances_offset();
  f.environment = in.environment_instances;
  f.records = in.records;
  f.albedo_records = in.albedo_records;
  f.sections = in.section_albedo;
  f.soup = in.soup;
  f.view = in.view;
  f.tlas = in.tlas;
  f.alpha_records = in.alpha_limits[0];
  f.section_slots = in.section_slots;
  f.soup_triangles = in.soup_triangles;
  const glow::Settings settings;
  gpu.Run([&](ID3D12GraphicsCommandList* list) { glow::RecordFind(list, f, 7, settings); });
  std::vector<glow::Piece> pieces;
  uint32_t found_count = 0, made = 0;
  const bool read = glow::ReadPieces(true, &pieces, &found_count, &made);
  check(read, "--glow-census: the find's readback");
  if (!read) {
    glow::Shutdown();
    return;
  }
  const uint32_t kept_found = std::min<uint32_t>(found_count, FF7RT_GLOW_MAX_FOUND);
  std::printf("--glow-census: %u glowing props found (at least %.1f nits), cut into %u pieces (%zu read)\n",
              found_count, settings.min_nits, made, pieces.size());
  // The found list, the scene's instances (from its first) and the soup, as the find read them.
  std::vector<uint32_t> found(size_t{kept_found} * 4);
  if (kept_found != 0) {
    const std::vector<uint8_t> bytes = gpu.Read(glow::WorkBuffer(), found.size() * 4, FF7RT_GLOW_FOUND_AT);
    memcpy(found.data(), bytes.data(), found.size() * 4);
  }
  constexpr uint32_t kSlots = capture::Manager::kSceneDrawSlots;
  const std::vector<uint8_t> descs =
      gpu.Read(manager.instances(), size_t{in.environment_instances + kSlots} * 64, manager.instances_offset());
  const std::vector<uint8_t> soup = gpu.Read(manager.soup(), size_t{in.soup_triangles} * 36);
  const std::string dump_path = EnvValue("FF7RT_GLOW_DUMP");
  std::ofstream dump;
  if (!dump_path.empty()) dump.open(dump_path, std::ios::binary);
  std::vector<V3> dirs;
  constexpr int kDirs = 64, kGrid = 128;
  for (int i = 0; i < kDirs; ++i) {  // a Fibonacci sphere
    const double z = 1 - (i + 0.5) * 2 / kDirs, s = std::sqrt(std::max(0.0, 1 - z * z));
    const double phi = i * 2.39996322972865332;
    dirs.push_back({s * std::cos(phi), s * std::sin(phi), z});
  }
  struct Row {
    uint32_t index, slot, triangles, pieces;
    double nits, radius, area, area_ratio, front, sil, model, worst_front, worst_sil, side_model, side_sil;
    bool cut_out;
    double outward;
    double centre[3];  // its box's, world cm
  };
  std::vector<Row> rows;
  std::vector<uint8_t> grid;
  const auto prop_most = [&](uint32_t index) {
    float most = 0;
    for (const glow::Piece& p : pieces)
      if (p.found == index) most += glow::Most(p);
    return most;
  };
  double worst_area = 0, power_sil = 0, power_model = 0, power_front = 0;
  uint32_t unusable = 0;
  for (uint32_t index = 0; index < kept_found; ++index) {
    const uint32_t instance = found[index * 4], slot = found[index * 4 + 1] & 0x7FFFFFFFu, first = found[index * 4 + 2],
                   triangles = found[index * 4 + 3];
    Row row{index, slot, triangles, 0};
    row.cut_out = (found[index * 4 + 1] >> 31) != 0;
    const size_t at = size_t{in.environment_instances + instance} * 64;
    float r[12];
    memcpy(r, descs.data() + at, sizeof(r));
    std::vector<V3> corners;
    corners.reserve(size_t{triangles} * 3);
    V3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
    double area = 0;
    for (uint32_t t = 0; t < triangles; ++t) {
      float m[9];
      memcpy(m, soup.data() + size_t{first + t} * 36, sizeof(m));
      bool finite = true;
      for (float x : m) finite = finite && std::abs(x) < 1e30f;
      if (!finite) continue;
      V3 w[3];
      for (int k = 0; k < 3; ++k) {
        const float* p = &m[k * 3];
        w[k] = {r[0] * p[0] + r[1] * p[1] + r[2] * p[2] + r[3] - pre[0],
                r[4] * p[0] + r[5] * p[1] + r[6] * p[2] + r[7] - pre[1],
                r[8] * p[0] + r[9] * p[1] + r[10] * p[2] + r[11] - pre[2]};
        corners.push_back(w[k]);
        lo = {std::min(lo.x, w[k].x), std::min(lo.y, w[k].y), std::min(lo.z, w[k].z)};
        hi = {std::max(hi.x, w[k].x), std::max(hi.y, w[k].y), std::max(hi.z, w[k].z)};
      }
      area += 0.5 * Length(Cross(w[1] - w[0], w[2] - w[0]));
    }
    if (corners.empty()) continue;
    if (dump.is_open()) {
      const uint32_t head[3] = {index, slot, static_cast<uint32_t>(corners.size())};
      dump.write(reinterpret_cast<const char*>(head), sizeof(head));
      for (const V3& c : corners) {
        const float p[3] = {static_cast<float>(c.x), static_cast<float>(c.y), static_cast<float>(c.z)};
        dump.write(reinterpret_cast<const char*>(p), sizeof(p));
      }
    }
    const V3 centre{(lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2};
    double radius = 0;
    for (const V3& c : corners) radius = std::max(radius, Length(c - centre));
    row.radius = radius;
    row.area = area;
    row.centre[0] = centre.x;
    row.centre[1] = centre.y;
    row.centre[2] = centre.z;
    // Which way its faces' front sides (glow.hlsl's: the game's winding counter-clockwise) point: out of its centre
    // (+1) or into it (-1), area-weighted: a closed mesh's +1.
    double out = 0, out_abs = 0;
    for (size_t t = 0; t + 2 < corners.size(); t += 3) {
      const V3 n = Cross(corners[t + 2] - corners[t], corners[t + 1] - corners[t]);
      const V3 c{(corners[t].x + corners[t + 1].x + corners[t + 2].x) / 3,
                 (corners[t].y + corners[t + 1].y + corners[t + 2].y) / 3,
                 (corners[t].z + corners[t + 1].z + corners[t + 2].z) / 3};
      out += Dot(n, c - centre);
      out_abs += std::abs(Dot(n, c - centre));
    }
    row.outward = out / std::max(out_abs, 1e-12);
    // Its pieces as lights.
    std::vector<lamps::Lamp> lights;
    double pieces_area = 0;
    const float most = prop_most(index);
    for (const glow::Piece& p : pieces) {
      if (p.found != index) continue;
      ++row.pieces;
      pieces_area += p.area;
      row.nits = Luminance(p.glow[0], p.glow[1], p.glow[2]);
      lamps::Lamp lamp;
      if (glow::ToLamp(p, most, settings, &lamp)) lights.push_back(lamp);
      else ++unusable;
    }
    row.area_ratio = pieces_area / std::max(area, 1e-9);
    worst_area = std::max(worst_area, std::abs(row.area_ratio - 1));
    // Toward each direction: the front faces' projected area, the silhouette, and what the pieces show.
    std::vector<double> front(kDirs), sil(kDirs), model(kDirs);
    for (int d = 0; d < kDirs; ++d) {
      const V3 w = dirs[d];
      for (size_t t = 0; t + 2 < corners.size(); t += 3) {
        const V3 n = Cross(corners[t + 2] - corners[t], corners[t + 1] - corners[t]);  // its front side's
        front[d] += 0.5 * std::max(0.0, Dot(n, w));
      }
      sil[d] = Silhouette(corners, centre, radius * 1.001, w, kGrid, &grid);
      const float fw[3] = {static_cast<float>(w.x), static_cast<float>(w.y), static_cast<float>(w.z)};
      for (const lamps::Lamp& l : lights) model[d] += glow::Shows(l, fw);
    }
    double peak = 0;
    for (int d = 0; d < kDirs; ++d) {
      row.front += front[d] / kDirs;
      row.sil += sil[d] / kDirs;
      row.model += model[d] / kDirs;
      peak = std::max(peak, sil[d]);
    }
    // The worst direction (relative to the prop's brightest), and across the most distinct axis of the silhouettes.
    for (int d = 0; d < kDirs; ++d) {
      row.worst_front = std::max(row.worst_front, std::abs(model[d] - front[d]) / std::max(peak, 1e-9));
      row.worst_sil = std::max(row.worst_sil, std::abs(model[d] - sil[d]) / std::max(peak, 1e-9));
    }
    int least = 0;
    for (int d = 1; d < kDirs; ++d)
      if (sil[d] < sil[least]) least = d;
    row.side_model = model[least];
    row.side_sil = sil[least];
    power_sil += row.nits * row.sil;
    power_model += row.nits * row.model;
    power_front += row.nits * row.front;
    rows.push_back(row);
  }
  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.nits * a.sil > b.nits * b.sil; });
  std::printf("  the pieces' area against the props': within %.2f%%; %u pieces unusable as lights\n", worst_area * 100,
              unusable);
  std::printf(
      "  their light (glow luminance x what they show, the mean of 64 directions): silhouettes %.4g nits cm^2, "
      "front faces %.4g (%.3fx), the pieces %.4g (%.3fx)\n",
      power_sil, power_front, power_front / std::max(power_sil, 1e-9), power_model,
      power_model / std::max(power_sil, 1e-9));
  std::printf("  %5s %5s %3s %6s %6s %8s %7s %9s %9s %9s %9s %7s %7s %9s %9s\n", "found", "slot", "cut", "tris",
              "pieces", "nits", "r cm", "area cm2", "sil cm2", "front", "pieces", "worst f", "worst s", "least sil",
              "pieces");
  std::printf("  (out: its front faces out of its centre +1, into it -1; its box's centre, world cm)\n");
  for (const Row& row : rows)
    std::printf(
        "  %5u %5u %3s %6u %6u %8.1f %7.1f %9.0f %9.0f %9.0f %9.0f %7.3f %7.3f %9.0f %9.0f  out %+.2f  at %.1f %.1f "
        "%.1f\n",
        row.index, row.slot, row.cut_out ? "yes" : "no", row.triangles, row.pieces, row.nits, row.radius, row.area,
        row.sil, row.front, row.model, row.worst_front, row.worst_sil, row.side_sil, row.side_model, row.outward,
        row.centre[0], row.centre[1], row.centre[2]);
  // A prop found twice: another of its section, its triangles, within a centimetre of its box (one drawn twice).
  uint32_t twice = 0;
  for (size_t a = 0; a < rows.size(); ++a)
    for (size_t b = a + 1; b < rows.size(); ++b) {
      const Row &x = rows[a], &y = rows[b];
      const double dx = x.centre[0] - y.centre[0], dy = x.centre[1] - y.centre[1], dz = x.centre[2] - y.centre[2];
      if (x.slot == y.slot && x.triangles == y.triangles && dx * dx + dy * dy + dz * dz < 1) ++twice;
    }
  std::printf("  props found twice (another of its section and triangles within 1 cm of its box): %u\n", twice);
  // The pieces of the largest prop and of the first prop of each other section.
  std::printf(
      "  pieces: found, centre (world cm), radius, area, axis, along, against, across, reach, open along, "
      "against, across\n");
  std::vector<uint32_t> listed_slots;
  for (size_t r = 0; r < rows.size(); ++r) {
    if (r != 0 && std::find(listed_slots.begin(), listed_slots.end(), rows[r].slot) != listed_slots.end()) continue;
    listed_slots.push_back(rows[r].slot);
    for (const glow::Piece& p : pieces) {
      if (p.found != rows[r].index) continue;
      lamps::Lamp lamp;
      const bool ok = glow::ToLamp(p, prop_most(p.found), settings, &lamp);
      std::printf(
          "    %3u %8.1f %8.1f %8.1f  %6.1f %7.0f  %6.3f %6.3f %6.3f  %7.0f %7.0f %7.0f  %6.0f  %5.2f %5.2f %5.2f\n",
          p.found, p.centre[0], p.centre[1], p.centre[2], p.radius, p.area, p.axis[0], p.axis[1], p.axis[2], p.toward,
          p.against, p.across, ok ? 1 / lamp.inv_radius : 0.0f, p.open[0], p.open[1], p.open[2]);
    }
  }
  check(worst_area < 0.005, "--glow-census: the pieces' area against the props'");
  check(unusable == 0, "--glow-census: every piece usable as a light");
  glow::Shutdown();
}

void GlowLearning::Before(ID3D12GraphicsCommandList* list) {
  if (fresh == 0) return;
  ff7rt::probes::UseLamps(list, fresh);
  fresh = 0;
}

void GlowLearning::After(ID3D12GraphicsCommandList* list, uint32_t frame) {
  if (!on || count == nullptr || *count == 0) return;
  glow::RecordSeen(list, ff7rt::probes::ListBuffer(), ff7rt::probes::GlowSeenAt(), frame, lights.generation());
}

void GlowLearning::Learn() {
  if (!on || count == nullptr || *count == 0) return;
  glow::SeenRecord record;
  if (!glow::ReadSeen(&record) || !lights.Learn(record)) return;
  const std::vector<lamps::Lamp>& given = lights.given();
  uint32_t written = 0;
  const D3D12_GPU_VIRTUAL_ADDRESS slot = ff7rt::probes::UploadLamps(
      lamps.empty() ? nullptr : lamps.data(), static_cast<uint32_t>(lamps.size()), true, nullptr, given.data(),
      static_cast<uint32_t>(given.size()), lights.given_boxes().data(), &lights.tree(), &written,
      lights.given_scale().size() == given.size() ? lights.given_scale().data() : nullptr);
  if (slot == 0 || written != given.size()) return;
  fresh = slot;
  if (address != nullptr) *address = slot;
}

D3D12_GPU_VIRTUAL_ADDRESS GiveGlowLights(ff7rt::test::Gpu& gpu, ff7rt::test::GiScene& scene, ff7rt::test::Checks& check,
                                         const ff7rt::gi::LightInputs& in, const std::vector<uint8_t>& view,
                                         const float camera[3], const std::vector<lamps::Lamp>& lamps,
                                         uint32_t* glow_count, bool judge_time, GlowLearning* learning) {
  *glow_count = 0;
  std::string error;
  if (view.size() < FF7RT_VIEW_PRE_VIEW_TRANSLATION + 12 || !glow::Initialize(gpu.device, &error)) {
    check(false, "--glow: the glow lights: " + (error.empty() ? std::string("no View") : error));
    return 0;
  }
  capture::Manager& manager = scene.kalm.manager;
  glow::FindInputs f;
  f.instances = manager.instances()->GetGPUVirtualAddress() + manager.instances_offset();
  f.environment = in.environment_instances;
  f.records = in.records;
  f.albedo_records = in.albedo_records;
  f.sections = in.section_albedo;
  f.soup = in.soup;
  f.view = in.view;
  f.tlas = in.tlas;
  f.alpha_records = in.alpha_limits[0];
  f.section_slots = in.section_slots;
  f.soup_triangles = in.soup_triangles;
  const glow::Settings& settings = learning->settings;
  // The find, its pieces' openness and its readback: their GPU time and each step's (the clear, GlowFind, GlowPieces,
  // GlowOpen, the readback's copy), the medians of 8 after a first.
  ID3D12QueryHeap* queries = nullptr;
  const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 6, 0};
  gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
  ID3D12Resource* stamps = gpu.Uav(6 * sizeof(uint64_t));
  UINT64 ticks = 1;
  gpu.queue()->GetTimestampFrequency(&ticks);
  std::vector<double> find_ms, step_ms[5];
  for (uint32_t round = 0; round < 9; ++round) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      if (queries != nullptr) list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
      glow::RecordFind(list, f, 7, settings, {}, queries);
      if (queries == nullptr) return;
      list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 5);
      list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 6, stamps, 0);
    });
    if (round == 0 || queries == nullptr) continue;
    const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 6);
    const auto ms = [&](int from, int to) {
      return static_cast<double>(t[to] - t[from]) * 1000.0 / static_cast<double>(ticks);
    };
    find_ms.push_back(ms(0, 5));
    for (int k = 0; k < 5; ++k) step_ms[k].push_back(ms(k, k + 1));
  }
  stamps->Release();
  if (queries != nullptr) queries->Release();
  std::vector<glow::Piece> pieces;
  uint32_t found = 0, made = 0;
  const bool read = glow::ReadPieces(true, &pieces, &found, &made);
  // (glow:: kept up for R4's counts between the frames: GlowLearning; the test's finish shuts it down.)
  check(read, "--glow: the glow lights' find read back");
  if (!read) return 0;
  static_assert(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP == 0, "the View's clip from its start");
  float clip[16], pre[3];
  memcpy(clip, view.data(), sizeof(clip));
  memcpy(pre, view.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, sizeof(pre));
  glow::Lights& lights = learning->lights;
  lights.Clear();
  learning->lamps = lamps;
  for (int k = 0; k < 3; ++k) lights.Update(pieces, settings, clip, pre, camera, k, lamps);
  const std::vector<lamps::Lamp>& given = lights.given();
  // The kept list's update with its tree on the CPU, a find's (every glow::kFindFrames-th frame), and the tree alone
  // again for its part: the median of 20 (on a copy, kept on).
  std::vector<double> update_ms, tree_ms;
  {
    glow::Lights timed = lights;
    std::vector<uint8_t> tree_bytes;
    using Clock = std::chrono::steady_clock;
    for (int k = 0; k < 20; ++k) {
      const Clock::time_point t0 = Clock::now();
      timed.Update(pieces, settings, clip, pre, camera, 3 + k, lamps);
      const Clock::time_point t1 = Clock::now();
      tree_bytes.clear();
      glow::BuildTree(timed.given().data(), static_cast<uint32_t>(timed.given().size()), &tree_bytes);
      const Clock::time_point t2 = Clock::now();
      update_ms.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
      tree_ms.push_back(std::chrono::duration<double, std::milli>(t2 - t1).count());
    }
  }
  const double find_t = find_ms.empty() ? 0.0 : Percentile(find_ms, 0.5);
  const auto step_t = [&](int k) { return step_ms[k].empty() ? 0.0 : Percentile(step_ms[k], 0.5); };
  const double update_t = Percentile(update_ms, 0.5), tree_t = Percentile(tree_ms, 0.5);
  std::printf(
      "--glow: the glow lights' find (its openness and readback too) %.3f ms of GPU time (the median of 8: the "
      "clear %.3f, GlowFind %.3f, GlowPieces %.3f, GlowOpen %.3f, the copy %.3f); the kept list's update with its "
      "tree %.3f ms of CPU time a find (the tree %.3f of it; the median of 20)%s\n",
      find_t, step_t(0), step_t(1), step_t(2), step_t(3), step_t(4), update_t, tree_t,
      judge_time ? "" : " (not judged under GPU-based validation)");
  if (judge_time) {
    check(!find_ms.empty() && find_t <= 0.05, "--glow: the glow lights' find takes more than 0.05 ms of GPU time");
    check(update_t <= 0.2, "--glow: the glow lights' kept list and tree take more than 0.2 ms of CPU time a find");
  }
  // Their power (glow x what they show summed over their sides) given against the pieces' own: whole once kept. A
  // piece of a prop drawn twice in one place (capture 8760: two instances of one mesh at one transform) counts once,
  // as the kept list takes the two (lamps::SameLight: one key within 1 cm) and the rays meet one surface.
  double power_pieces = 0, power_given = 0;
  const auto lum = [](const float* c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; };
  uint32_t twins = 0;
  for (size_t i = 0; i < pieces.size(); ++i) {
    const glow::Piece& p = pieces[i];
    const auto twin = [&](const glow::Piece& q) {
      const float dx = q.centre[0] - p.centre[0], dy = q.centre[1] - p.centre[1], dz = q.centre[2] - p.centre[2];
      return q.key == p.key && q.found != p.found && dx * dx + dy * dy + dz * dz <= 1.0f;
    };
    if (std::any_of(pieces.begin(), pieces.begin() + static_cast<std::ptrdiff_t>(i), twin)) {
      ++twins;
      continue;
    }
    power_pieces += lum(p.glow) * (p.toward + p.against + p.across);
  }
  for (const lamps::Lamp& l : given)
    power_given += lum(l.color) * std::sqrt(l.direction[0] * l.direction[0] + l.direction[1] * l.direction[1] +
                                            l.direction[2] * l.direction[2]);
  const glow::TreeStats& tree = lights.tree_stats();
  uint32_t written = 0;
  const D3D12_GPU_VIRTUAL_ADDRESS address =
      ff7rt::probes::UploadLamps(lamps.empty() ? nullptr : lamps.data(), static_cast<uint32_t>(lamps.size()), true,
                                 nullptr, given.empty() ? nullptr : given.data(), static_cast<uint32_t>(given.size()),
                                 given.empty() ? nullptr : lights.given_boxes().data(), &lights.tree(), &written,
                                 lights.given_scale().size() == given.size() ? lights.given_scale().data() : nullptr);
  check(given.empty() || written == given.size(), "--glow: the glow lights not all written with their tree");
  *glow_count = address != 0 ? written : 0u;
  std::printf(
      "--glow: the glow lights: %u props found, %u pieces made (%u of them a twin's: a prop drawn twice in one place); "
      "%zu props kept, %zu lights given, their power %.4f of the pieces'; their tree %u nodes, %u steps from its root "
      "to a light; %u props lifted by a white of %.1f nits, the strongest %.0f cd\n",
      found, made, twins, lights.props().size(), given.size(), power_pieces > 0 ? power_given / power_pieces : 0.0,
      tree.nodes, tree.depth, lights.lifted(), settings.white, lights.strongest());
  check(given.empty() || lights.lifted() != 0 || std::fabs(power_given / power_pieces - 1) <= 1e-3,
        "--glow: the glow lights given are not the pieces whole after three updates");
  return address;
}

}  // namespace ff7rt::probes_test
