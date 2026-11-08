// Offline test of the environment capture's decode (src/capture_decode.hlsl) on real game data: the mesh arrays of the
// rendering groups one Kalm base-pass dispatch references and the triangles Python decodes from them
// (tools/export_decode_reference.py writes both into one folder).
// decode_test <folder> [--gbv]: for each group g<g>_*.bin found,
//   1. the work list as cut-style runs (entries grouped by mesh) is sized, placed and decoded: every entry's offset,
//      every mesh's triangle count and every triangle (bit for bit) must be the expected one, and nothing may be
//      written past the soup;
//   2. the same with corrupted data appended (meshlets past the game's limits or the copies' ends, wrapping ranges,
//      vertex references out of range, an entry of another mesh, runs out of range, an empty run): each must be
//      skipped or stored inactive, and counted exactly;
//   3. case 2 with the soup five triangles short: those triangles dropped and counted, nothing written past the end.
// The Direct3D 12 debug layer is on (--gbv: GPU-based validation too). Exit code 0 when everything matches.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <string>
#include <vector>

#include "capture.hpp"
#include "gpu.hpp"

namespace {

using ff7rt::test::Gpu;

constexpr uint32_t kSkipped = 0xFFFFFFFFu;
constexpr uint32_t kNaN = 0x7FC00000u;
constexpr uint32_t kGuard = 64;  // triangles after the soup that must stay untouched
constexpr uint8_t kFill = 0xCD;

using Triangle = std::vector<uint32_t>;  // nine float bit patterns

// One group's copies, the work list and what the decode must make of it.
struct Case {
  std::vector<uint32_t> meshlets, uvi, prim, positions;  // positions as float bits
  std::vector<uint32_t> entries;                         // (mesh, meshlet) pairs, in run order
  std::vector<uint32_t> runs;                            // per mesh: entry count, first entry, 0, 0
  std::vector<bool> run_bad;                             // per mesh: the run lies outside the entries
  std::vector<bool> entry_skipped;                       // per entry
  std::vector<std::vector<Triangle>> triangles;          // per entry: its triangles, inactive ones all NaN
  uint32_t mesh_count() const { return static_cast<uint32_t>(runs.size() / 4); }
  uint32_t entry_count() const { return static_cast<uint32_t>(entries.size() / 2); }
};

uint32_t Pack(uint32_t a, uint32_t b, uint32_t c) { return a | (b << 10) | (c << 20); }

Triangle Vertex3(const Case& c, uint32_t v) {
  Triangle t;
  for (int k = 0; k < 3; ++k)
    for (int i = 0; i < 3; ++i) t.push_back(c.positions[v * 3 + i]);
  return t;
}

// The real group: the exported work list (mesh = i % 7) regrouped into runs, its triangles from the reference.
bool LoadCase(const std::filesystem::path& folder, int g, Case* c) {
  const auto file = [&](const char* name) { return folder / ("g" + std::to_string(g) + "_" + name + ".bin"); };
  if (!std::filesystem::exists(file("expected"))) return false;
  c->meshlets = ff7rt::test::ReadArray<uint32_t>(file("meshlets"));
  c->uvi = ff7rt::test::ReadArray<uint32_t>(file("uvi"));
  c->prim = ff7rt::test::ReadArray<uint32_t>(file("prim"));
  c->positions = ff7rt::test::ReadArray<uint32_t>(file("positions"));
  const std::vector<uint32_t> work = ff7rt::test::ReadArray<uint32_t>(file("entries"));
  const std::vector<uint32_t> expected = ff7rt::test::ReadArray<uint32_t>(file("expected"));
  std::vector<std::vector<Triangle>> by_entry;
  size_t at = 0;
  for (size_t e = 0; e < work.size() / 2; ++e) {
    const uint32_t n = expected[at++];
    std::vector<Triangle> tris(n);
    for (uint32_t t = 0; t < n; ++t, at += 9) tris[t].assign(expected.begin() + at, expected.begin() + at + 9);
    by_entry.push_back(std::move(tris));
  }
  uint32_t meshes = 0;
  for (size_t e = 0; e < work.size() / 2; ++e) meshes = std::max(meshes, work[e * 2] + 1);
  for (uint32_t mesh = 0; mesh < meshes; ++mesh) {
    const uint32_t first = c->entry_count();
    for (size_t e = 0; e < work.size() / 2; ++e) {
      if (work[e * 2] != mesh) continue;
      c->entries.insert(c->entries.end(), {mesh, work[e * 2 + 1]});
      c->entry_skipped.push_back(false);
      c->triangles.push_back(by_entry[e]);
    }
    c->runs.insert(c->runs.end(), {c->entry_count() - first, first, 0, 0});
    c->run_bad.push_back(false);
  }
  return true;
}

// Case 2: bad data appended to a real group, each piece with the result it must have.
Case Corrupt(const Case& real) {
  Case c = real;
  const uint32_t uvi_n = static_cast<uint32_t>(c.uvi.size()), prim_n = static_cast<uint32_t>(c.prim.size());
  const uint32_t vertex_count = static_cast<uint32_t>(c.positions.size() / 3);
  c.uvi.insert(c.uvi.end(), {0, 0x55555556u /* times 3 wraps to 2 */, vertex_count});
  c.prim.insert(c.prim.end(), {Pack(0, 0, 0), Pack(0, 1, 0), Pack(0, 2, 0), Pack(0, 0, 3) /* local 3 of 3 */});
  const uint32_t uvi_end = uvi_n + 3, prim_end = prim_n + 4;
  const uint32_t first_meshlet = static_cast<uint32_t>(c.meshlets.size() / 4);
  const uint32_t added[][4] = {
      {3, uvi_n, 4, prim_n},           // A: valid ranges; triangle 0 stored, 1-3 have bad vertices
      {129, 0, 1, 0},                  // more vertices than the game's mesh shader draws
      {3, 0, 129, 0},                  // more triangles than it draws
      {3, 0xFFFFFFF0u, 1, 0},          // vertex range wraps
      {3, 0, 10, prim_end - 2},        // triangles past the end
      {3, 0, 1, 0xFFFFFFF8u},          // triangle range wraps
      {3, uvi_end - 1, 1, 0},          // vertices past the end
  };
  for (const auto& m : added) c.meshlets.insert(c.meshlets.end(), {m[0], m[1], m[2], m[3]});
  const uint32_t meshlet_end = first_meshlet + static_cast<uint32_t>(std::size(added));

  const uint32_t mesh = c.mesh_count(), first = c.entry_count();
  for (uint32_t i = 0; i < std::size(added); ++i) {
    c.entries.insert(c.entries.end(), {mesh, first_meshlet + i});
    c.entry_skipped.push_back(i != 0);
    c.triangles.push_back({});
  }
  const Triangle inactive(9, kNaN);
  c.triangles[first] = {Vertex3(c, 0), inactive, inactive, inactive};
  c.entries.insert(c.entries.end(), {mesh, meshlet_end});  // meshlet out of range
  c.entry_skipped.push_back(true);
  c.triangles.push_back({});
  c.entries.insert(c.entries.end(), {3, first_meshlet});  // claims mesh 3 inside this mesh's run
  c.entry_skipped.push_back(true);
  c.triangles.push_back({});
  c.runs.insert(c.runs.end(), {c.entry_count() - first, first, 0, 0});
  c.run_bad.push_back(false);
  c.runs.insert(c.runs.end(), {5, c.entry_count() - 2, 0, 0});  // past the end of the entries
  c.run_bad.push_back(true);
  c.runs.insert(c.runs.end(), {1, 0xFFFFFFFFu, 0, 0});  // first entry out of range
  c.run_bad.push_back(true);
  c.runs.insert(c.runs.end(), {0, 0, 0, 0});  // empty
  c.run_bad.push_back(false);
  return c;
}

struct Counts {
  uint32_t skipped_entries = 0, inactive = 0, stored = 0, skipped_meshes = 0;
  bool operator==(const Counts&) const = default;
};

// Sizes, places and decodes one case; `short_by` makes the soup that many triangles too small. True when it matches.
bool RunCase(Gpu& gpu, const Case& c, uint32_t short_by, const char* label) {
  ID3D12Resource* inputs[6] = {gpu.Upload(c.meshlets), gpu.Upload(c.uvi),     gpu.Upload(c.prim),
                               gpu.Upload(c.positions), gpu.Upload(c.entries), gpu.Upload(c.runs)};
  ff7rt::capture::DecodeInputs in;
  in.meshlets = inputs[0]->GetGPUVirtualAddress();
  in.unique_vertex_indices = inputs[1]->GetGPUVirtualAddress();
  in.primitive_indices = inputs[2]->GetGPUVirtualAddress();
  in.positions = inputs[3]->GetGPUVirtualAddress();
  in.entries = inputs[4]->GetGPUVirtualAddress();
  in.runs = inputs[5]->GetGPUVirtualAddress();
  in.meshlet_count = static_cast<uint32_t>(c.meshlets.size() / 4);
  in.uvi_count = static_cast<uint32_t>(c.uvi.size());
  in.prim_count = static_cast<uint32_t>(c.prim.size());
  in.vertex_count = static_cast<uint32_t>(c.positions.size() / 3);
  in.entry_count = c.entry_count();
  in.mesh_count = c.mesh_count();
  const uint32_t meshes = c.mesh_count(), entries = c.entry_count();

  ID3D12Resource* mesh_triangles = gpu.Uav(size_t{meshes} * 4, kFill);
  ID3D12Resource* entry_offsets = gpu.Uav(size_t{entries} * 4, kFill);
  ID3D12Resource* counters = gpu.Uav(16, kFill);
  ff7rt::capture::DecodeOutputs out;
  out.mesh_triangles = mesh_triangles->GetGPUVirtualAddress();
  out.entry_offsets = entry_offsets->GetGPUVirtualAddress();
  out.counters = counters->GetGPUVirtualAddress();
  gpu.Run([&](ID3D12GraphicsCommandList* list) { ff7rt::capture::RecordSize(list, in, out); });
  const std::vector<uint32_t> got_triangles = gpu.ReadArray<uint32_t>(mesh_triangles, meshes);
  const std::vector<uint32_t> got_offsets = gpu.ReadArray<uint32_t>(entry_offsets, entries);

  // What Size must give: in every good run, offsets in run order (skipped entries ~0) and the run's total.
  int wrong = 0;
  std::vector<uint32_t> want_offsets(entries, 0xCDCDCDCDu);
  for (uint32_t mesh = 0; mesh < meshes; ++mesh) {
    uint32_t total = 0;
    if (!c.run_bad[mesh]) {
      for (uint32_t j = 0; j < c.runs[mesh * 4]; ++j) {
        const uint32_t e = c.runs[mesh * 4 + 1] + j;
        want_offsets[e] = c.entry_skipped[e] ? kSkipped : total;
        if (!c.entry_skipped[e]) total += static_cast<uint32_t>(c.triangles[e].size());
      }
    }
    if (got_triangles[mesh] != total && ++wrong <= 3)
      std::printf("  %s: mesh %u has %u triangles, expected %u\n", label, mesh, got_triangles[mesh], total);
  }
  for (uint32_t e = 0; e < entries; ++e)
    if (got_offsets[e] != want_offsets[e] && ++wrong <= 3)
      std::printf("  %s: entry %u offset %u, expected %u\n", label, e, got_offsets[e], want_offsets[e]);

  // The CPU places the meshes, as the add-on will.
  std::vector<uint32_t> mesh_base(meshes);
  uint32_t total = 0;
  for (uint32_t mesh = 0; mesh < meshes; ++mesh) {
    mesh_base[mesh] = total;
    total += got_triangles[mesh];
  }
  ID3D12Resource* base_buffer = gpu.Upload(mesh_base);
  ID3D12Resource* soup = gpu.Uav((size_t{total} + kGuard) * 36, kFill);
  in.mesh_base = base_buffer->GetGPUVirtualAddress();
  out.soup = soup->GetGPUVirtualAddress();
  out.soup_triangles = total - short_by;
  gpu.Run([&](ID3D12GraphicsCommandList* list) { ff7rt::capture::RecordDecode(list, in, out); });
  const std::vector<uint32_t> got_soup = gpu.ReadArray<uint32_t>(soup, (size_t{total} + kGuard) * 9);
  const std::vector<uint32_t> got_counters = gpu.ReadArray<uint32_t>(counters, 4);

  // Every triangle in its place (or untouched past the end), nothing else written past the end, exact counts.
  Counts want;
  std::vector<bool> covered(size_t{total} + kGuard, false);
  for (uint32_t mesh = 0; mesh < meshes; ++mesh) {
    if (c.run_bad[mesh]) {
      ++want.skipped_meshes;
      continue;
    }
    for (uint32_t j = 0; j < c.runs[mesh * 4]; ++j) {
      const uint32_t e = c.runs[mesh * 4 + 1] + j;
      if (c.entry_skipped[e]) {
        ++want.skipped_entries;
        continue;
      }
      for (size_t t = 0; t < c.triangles[e].size(); ++t) {
        const size_t slot = size_t{mesh_base[mesh]} + want_offsets[e] + t;
        const Triangle& tri = c.triangles[e][t];
        const bool dropped = slot >= out.soup_triangles, inactive = tri[0] == kNaN;
        dropped || inactive ? ++want.inactive : ++want.stored;
        if (dropped) continue;
        covered[slot] = true;
        if (!std::equal(tri.begin(), tri.end(), got_soup.begin() + slot * 9) && ++wrong <= 3)
          std::printf("  %s: entry %u triangle %zu differs (first float bits %08x, expected %08x)\n", label, e, t,
                      got_soup[slot * 9], tri[0]);
      }
    }
  }
  size_t stray = 0;
  for (size_t slot = 0; slot < covered.size(); ++slot) {
    if (covered[slot]) continue;
    for (int i = 0; i < 9; ++i) stray += got_soup[slot * 9 + i] != 0xCDCDCDCDu;
  }
  const Counts got = {got_counters[0], got_counters[1], got_counters[2], got_counters[3]};
  const bool pass = wrong == 0 && stray == 0 && got == want;
  std::printf("%s: %u meshes, %u entries, %u triangles in the soup of %u: counters (skipped entries %u, inactive or "
              "dropped %u, stored %u, skipped meshes %u), expected (%u, %u, %u, %u); %d wrong, %zu stray words: %s\n",
              label, meshes, entries, total, out.soup_triangles, got.skipped_entries, got.inactive, got.stored,
              got.skipped_meshes, want.skipped_entries, want.inactive, want.stored, want.skipped_meshes, wrong, stray,
              pass ? "ok" : "WRONG");
  for (ID3D12Resource* r : inputs) r->Release();
  for (ID3D12Resource* r : {mesh_triangles, entry_offsets, counters, base_buffer, soup}) r->Release();
  return pass;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: decode_test <folder written by export_decode_reference.py> [--gbv]\n");
    return 2;
  }
  const bool gbv = argc > 2 && std::string(argv[2]) == "--gbv";
  Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  if (!ff7rt::capture::Initialize(gpu.device, &error)) {
    std::printf("Initialize failed: %s\n", error.c_str());
    return 1;
  }
  int groups = 0, failed = 0;
  for (int g = 0; g < 256; ++g) {
    Case real;
    if (!LoadCase(argv[1], g, &real)) continue;
    ++groups;
    const std::string name = "group " + std::to_string(g);
    const Case bad = Corrupt(real);
    failed += !RunCase(gpu, real, 0, name.c_str());
    failed += !RunCase(gpu, bad, 0, (name + " corrupted").c_str());
    failed += !RunCase(gpu, bad, 5, (name + " corrupted, soup 5 short").c_str());
  }
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = groups > 0 && failed == 0 && errors == 0;
  std::printf("%d groups, %d runs wrong, debug layer errors: %llu%s\n%s\n", groups, failed,
              static_cast<unsigned long long>(errors), gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  ff7rt::capture::Shutdown();
  return pass ? 0 : 1;
}
