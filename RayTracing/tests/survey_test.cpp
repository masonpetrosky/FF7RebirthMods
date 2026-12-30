// Offline test of our passes at the game's environment passes (src/capture/game_survey.hlsl, src/capture/survey.cpp) on
// fake game tables: the views of the Kalm chain 2570/2600/2622 and its base pass 11450, laid out in a shader-visible
// heap the way the game's tables are (one table per resource; arrays one descriptor per rendering group), every
// descriptor past the dumped groups left uninitialized so GPU-based validation reports any read of an element the
// dispatch does not reference (tools/export_survey_reference.py writes the views and the expected answers). survey_test
// <folder> [--gbv | --time]: per pass kind, the survey must find the referenced groups, their fingerprints (the same in
// every kind), array sizes and (base pass) origins exactly as computed in Python; copy requests must copy every array
// bit for bit and report found / not here / sizes differ / out of the arena exactly; a second run must skip the done
// requests. Also replace one UV stream under unchanged mesh sizes and check which triangles consume it. Exit code 0
// when all of it holds and the debug layer reports no errors. --time (no debug layer) also times each kind's survey
// without requests on the idle GPU, alone and ten in a row in one list: what a survey costs by itself, against the GPU
// time the game's log gives a survey in game (its barriers wait for the game's work before it).
// SPDX-License-Identifier: MIT

#include "capture/survey.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "geometry/mesh_views.hpp"
#include "gpu.hpp"

namespace {

using ff7rt::PassKind;
using ff7rt::test::Gpu;

struct View {
  uint32_t resource = 0, element = 0, first = 0, count = 0;
  std::string path, type;
};

struct ExpectedElement {
  uint64_t fingerprint = 0;
  std::vector<uint32_t> counts, strides;  // per array, the control points first
  uint32_t origin[3] = {};
};

// Read the first meshlet of each stream on the CPU, including its exact
// index order. The tile test repeats it until a full UV tile has been read.
struct MeshletReference {
  uint32_t triangles = 0, first = ~0u, end = 0, hash = 0, tile_hash = 0;
  void Read(const uint32_t* v) {
    for (uint32_t i = 0; i < ff7rt::survey::kUvTile; ++i) {
      const uint32_t* p = v + 3 * (i % triangles);
      tile_hash += (p[0] * 73856093u ^ p[1] * 19349663u ^ p[2] * 83492791u) * (2 * i + 1);
      if (i < triangles) {
        first = std::min(first, std::min({p[0], p[1], p[2]}));
        end = std::max(end, std::max({p[0], p[1], p[2]}) + 1);
        hash = tile_hash;
      }
    }
  }
};

struct Expected {
  MeshletReference meshlet[2];
  uint32_t work = 0, scanned = 0;
  std::map<uint32_t, ExpectedElement> elements;
};

uint32_t ElementSize(const std::string& type) {
  if (type == "u32" || type == "f32" || type == "f16x2") return 4;
  if (type == "u32x2") return 8;
  return static_cast<uint32_t>(std::stoul(type.substr(1)));
}

bool LoadKind(const std::filesystem::path& folder, std::vector<View>* views, Expected* expected) {
  std::ifstream manifest(folder / "manifest.txt");
  View v;
  while (manifest >> v.resource >> v.element >> v.path >> v.type >> v.first >> v.count) views->push_back(v);
  std::ifstream file(folder / "expected.txt");
  std::string line, word;
  while (std::getline(file, line)) {
    std::istringstream in(line);
    in >> word;
    if (word == "work") {
      in >> expected->work >> word >> expected->scanned;
    } else if (word == "element") {
      uint32_t e;
      std::string hex;
      in >> e >> word >> hex;
      ExpectedElement& x = expected->elements[e];
      x.fingerprint = std::stoull(hex, nullptr, 16);
      std::string token;
      while (in >> token) {
        if (token == "origin") {
          for (uint32_t& o : x.origin) {
            in >> hex;
            o = static_cast<uint32_t>(std::stoul(hex, nullptr, 16));
          }
          break;
        }
        uint32_t stride;
        in >> stride;
        x.counts.push_back(static_cast<uint32_t>(std::stoul(token)));
        x.strides.push_back(stride);
      }
    }
  }
  return !views->empty() && !expected->elements.empty();
}

constexpr uint32_t kRejections = 8 * ff7rt::survey::kRecordStride;
constexpr uint32_t kRejectionBytes = ff7rt::survey::kMaxRequests * 4;
constexpr uint32_t kRejectedTicket = 1337;
// The matched Chapter 12 batch spans nine UV tiles. Factor it into equal synthetic meshlets.
constexpr uint32_t kFlightTriangles = 1080562, kFlightMeshlet = 79;
static_assert(kFlightTriangles % kFlightMeshlet == 0 && kFlightTriangles / kFlightMeshlet <= 65536);
enum class Probe { kNormal, kRejected, kOutside, kMissingPositions, kTiles, kHole, kFlight };
// Two Kalm meshlets in a full mixed batch. The larger request puts its only run at the very last entry,
// over the single-row limit. The smaller one selects another element and writes a different soup range: between the
// pieces of the larger one, whose last triangles lie first (kOutside: its first piece ends past the soup).
bool MixedDecodes(Gpu& gpu, ID3D12DescriptorHeap* heap, const ff7rt::survey::GameBindings& game, ID3D12Resource* survey,
                  const Expected& expected, bool split, bool stale, std::vector<uint8_t>& reference,
                  Probe probe = Probe::kNormal, bool inspect = false, bool owned = false) {
  const bool reject = probe == Probe::kRejected || probe == Probe::kOutside;
  const bool hole = probe == Probe::kHole;
  const bool missing = probe == Probe::kMissingPositions;
  using namespace ff7rt::survey;
  constexpr uint32_t large = 65536;
  const uint32_t per_meshlet = probe == Probe::kFlight ? kFlightMeshlet : expected.meshlet[1].triangles;
  const uint32_t copies = probe == Probe::kFlight  ? kFlightTriangles / per_meshlet
                          : probe == Probe::kTiles ? kUvTile / per_meshlet + 1
                                                   : 1;
  const uint32_t triangles[] = {expected.meshlet[0].triangles, copies * per_meshlet + (stale ? 1u : 0u)};
  const uint32_t total = triangles[0] + triangles[1];
  constexpr uint32_t entries = 256, offsets = entries + large * 8;
  constexpr uint32_t stage = offsets + large * 4;
  std::vector<uint32_t> words(stage / 4 + 3 * (triangles[0] + std::min(triangles[1], kUvTile)));
  std::vector<uint8_t> requests(kDecodeRequestBytes);
  const uint32_t third = triangles[1] / 3;
  SoupMap maps[2];
  maps[1].pieces[2] = {2 * third, 0};
  maps[0].pieces[0] = {0, triangles[1] - 2 * third};
  maps[1].pieces[1] = {third, maps[0].pieces[0].at + triangles[0]};
  maps[1].pieces[0] = {0, maps[1].pieces[1].at + third};
  Outputs out;
  out.split_decode = split && !inspect;  // inspection alone must force the independent passes
  out.inspect_views = inspect;
  out.owned_uv = owned;
  out.residency_offset = kRejections;
  out.residency_bytes = kRejectionBytes;
  for (uint32_t i = 0; i < kMaxRequests; ++i) {
    DecodeRequest r;
    r.status_word = i * 4;
    r.ticket = probe == Probe::kRejected && i == 31 ? kRejectedTicket : i + 1;
    r.mesh_count = 1;
    r.mode = 1;
    r.fingerprint = 0;  // no such group
    if (i == 0 || i == 31) {
      const uint32_t e = i == 0 ? 0 : 1;
      r.mode = 2;
      r.fingerprint = expected.elements.at(e).fingerprint;
      r.runs = 128 + e * 32;
      r.mesh_triangles = r.runs + 16;
      r.mesh_base = r.runs + 20;
      r.entries = entries;
      r.entry_offsets = offsets;
      r.entry_count = e == 0 ? 1 : large;
      r.soup = maps[e];
      if (probe == Probe::kOutside && e == 1) ++r.soup.pieces[0].at;
      r.soup_triangles = triangles[e];
      r.uv_stage = stage + 12 * (e == 0 ? 0 : triangles[0]);
      const uint32_t count = e == 0 ? 1 : copies;
      words[r.runs / 4] = hole && e == 1 ? 0 : count;
      words[r.runs / 4 + 1] = r.entry_count - count;
      for (uint32_t j = 0; j < count; ++j) words[offsets / 4 + r.entry_count - count + j] = j * per_meshlet;
      words[r.mesh_triangles / 4] = triangles[e];
    } else if (i == 9 || i == 21) {
      r.mode = 2;
      r.entry_count = 8294;
      if (i == 21) words[i] = r.ticket;  // another list finished before us
    }
    AddDecodeRequest(requests.data(), out, r);
  }
  ID3D12Resource* upload = gpu.Upload(requests);
  ID3D12Resource* arena = gpu.Default(words.data(), words.size() * 4, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  ID3D12Resource* soup = gpu.Uav(total * 36, 0xCD);
  ID3D12Resource* uv = gpu.Uav(total * 12, 0xCD);
  out.requests = upload->GetGPUVirtualAddress();
  out.survey = survey->GetGPUVirtualAddress();
  out.arena = arena->GetGPUVirtualAddress();
  out.arena_bytes = static_cast<uint32_t>(words.size() * 4);
  out.soup = soup->GetGPUVirtualAddress();
  out.soup_uv = uv->GetGPUVirtualAddress();
  out.soup_triangles = total;
  out.copies = upload->GetGPUVirtualAddress();  // no cull data requested
  out.checkpoint_source = survey;
  out.checkpoint_target = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, kRecordBytes, D3D12_RESOURCE_FLAG_NONE);
  bool ok = out.request_count == kMaxRequests && out.max_meshes == 1 && GridFor(large).y == 2;
  size_t compared = 0;
  for (int pass = 0; pass < 2; ++pass) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      Record(list, game, out);
      if (owned) {
        // Another survey can use the original heap immediately on the same command list.
        list->SetDescriptorHeaps(1, &heap);
        Outputs next = out;
        next.owned_uv = false;
        next.survey_offset = kRecordStride;
        next.request_count = 0;
        Record(list, game, next);
      }
    });
    SurveyRecord result;
    const auto bytes = gpu.Read(survey, owned ? 2 * kRecordStride : kRecordStride);
    if (owned) {
      SurveyRecord next;
      ok &= Parse(bytes.data() + kRecordStride, 0, &next);
      ok &= next.elements[0].fingerprint == expected.elements.at(0).fingerprint;
    }
    ok &= Parse(bytes.data(), kMaxRequests, &result);
    if (split) {
      void* snapshot = nullptr;
      if (SUCCEEDED(out.checkpoint_target->Map(0, nullptr, &snapshot))) {
        SurveyRecord before;
        ok &= Parse(snapshot, kMaxRequests, &before);
        for (uint32_t i : {0u, 9u, 21u, 31u}) {
          ok &= before.request_status[i] == result.request_status[i];
          ok &= before.request_element[i] == result.request_element[i];
          if (hole && i == 31 && pass == 0) {
            ok &= before.request_counters[i][2] == 0 && before.request_counters[i][4] == 0;
            continue;  // Finish detects the hole after this checkpoint.
          }
          ok &= memcmp(before.request_counters[i], result.request_counters[i], sizeof(before.request_counters[i])) == 0;
        }
        out.checkpoint_target->Unmap(0, nullptr);
      } else ok = false;
    }
    for (uint32_t i = 0; i < kMaxRequests; ++i) {
      const bool matched = i == 0 || i == 31;
      // Kalm base meshlet zero, read independently from the packed triangles and unique indices.
      const auto& v = result.vertices[i];
      const bool verify = owned && pass == 0 && matched && (i == 0 || !(reject || missing || stale || hole));
      ok &= v.verified_uvs == (verify ? 3 * triangles[i ? 1 : 0] : 0);
      if (inspect && pass == 0 && matched && (i == 0 || !(reject || missing || stale || hole))) {
        const auto& ref = expected.meshlet[i ? 1 : 0];
        ok &= ~v.inverted_first == ref.first;
        ok &= v.first_end == ref.end && v.end == ref.end;
        ok &= v.first_hash == (i && copies != 1 ? ref.tile_hash : ref.hash);
      } else ok &= !v.inverted_first && !v.first_end && !v.end && !v.first_hash;
      const bool refused = reject && i == 31;
      const bool ran = matched && !refused && pass == 0;
      const uint32_t element = i == 0 ? 0 : 1;
      const uint32_t status = refused              ? probe == Probe::kOutside ? kOutOfArena : kResidencyChanged
                              : ran                ? kCopied
                              : matched || i == 21 ? kAlreadyDone
                                                   : kNotHere;
      ok &= result.request_status[i] == status && result.request_element[i] == (ran ? element : ~0u);
      const uint32_t counter = element == 0 ? 2 : missing ? 1 : (stale || hole) ? 4 : 2;
      for (uint32_t c = 0; c < 6; ++c)
        ok &= result.request_counters[i][c] == (ran && c == counter ? triangles[element] : 0u);
    }
    for (ID3D12Resource* target : {soup, uv}) {
      const uint32_t stride = target == soup ? 36 : 12;
      const auto placed = gpu.Read(target, total * stride);
      std::vector<uint8_t> data(placed.size());  // the smaller request's triangles, then the larger one's
      for (uint32_t t = 0; t < total; ++t) {
        const uint32_t slot = t < triangles[0] ? maps[0].At(t) : maps[1].At(t - triangles[0]);
        memcpy(&data[size_t{t} * stride], &placed[size_t{slot} * stride], stride);
      }
      if (!split) {
        reference.insert(reference.end(), data.begin(), data.end());
      } else if (inspect && target == uv && pass == 0) {
        const auto end = data.begin() + (reject || hole ? triangles[0] : total) * stride;
        if (owned) {
          // Decode the two normal half bit patterns independently from the survey counters.
          for (auto p = data.begin(); p != end; p += 4) {
            const bool first = p - data.begin() < triangles[0] * stride;
            uint16_t x = 0, y = 0;
            memcpy(&x, &*p, 2);
            memcpy(&y, &*(p + 2), 2);
            if (!first && (stale || missing)) {
              ok &= !x && !y;
              continue;
            }
            const uint32_t index = (x & 4095u) + ((y & 2047u) << 12);
            ok &= (x >> 12) == 2 && (y >> 11) == 6;
            const uint32_t sets = game.uv_sets;
            ok &= index % sets == 0;
            const auto& ref = expected.meshlet[first ? 0 : 1];
            ok &= index / sets >= ref.first && index / sets < ref.end;
          }
        } else ok &= std::all_of(data.begin(), end, [](uint8_t x) { return x == 0; });
        compared += data.size();
      } else {
        ok &= compared + data.size() <= reference.size() &&
              std::equal(data.begin(), data.end(), reference.begin() + compared);
        compared += data.size();
      }
      for (uint32_t t = 0; t < total; ++t) {
        const auto at = data.begin() + t * stride;
        // No positions or UVs, even inactive ones, may have been written for the refused request.
        if (missing && pass == 0 && target == uv && t >= triangles[0])
          ok &= std::all_of(at, at + stride, [](uint8_t b) { return b == 0; });
        const bool written = pass == 0 && (!(reject || hole) || t < triangles[0]);
        ok &= std::any_of(at, at + stride, [](uint8_t b) { return b != 0xCD; }) == written;
      }
      if (pass == 0) {
        ID3D12Resource* reset = gpu.Uav(total * stride, 0xCD);
        gpu.Run([&](ID3D12GraphicsCommandList* list) { list->CopyResource(target, reset); });
        reset->Release();
      }
    }
  }
  out.checkpoint_target->Release();
  for (ID3D12Resource* buffer : {upload, arena, soup, uv}) buffer->Release();
  return ok && (!split || compared == reference.size());
}

// Preserve the size of the Chapter 12 views and the number of triangles. Synthetic
// primitives alternate across both parities near the observed endpoints and the view limit.
// This checks the production reads on committed buffers, not sparse mapping or queue ordering.
template <typename Bind>
bool FlightUvs(Gpu& gpu, ID3D12DescriptorHeap* heap, const ff7rt::survey::GameBindings& game, ID3D12Resource* survey,
               const Expected& expected, uint32_t first_array, Bind bind) {
  constexpr uint32_t elements = ff7rt::survey::kOwnedUvCount;
  constexpr uint32_t vertex[] = {173, 515932, 1003755, 4074285, elements / 2 - 2, elements / 2 - 1};
  const auto uv = [](uint32_t v) { return 0x30002000u | (v & 4095u) | ((v >> 12) << 16); };
  const auto x = [](uint32_t v) { return 0x3f800000u | v; };
  std::vector<uint32_t> primitives(kFlightMeshlet);
  for (uint32_t t = 0; t < kFlightMeshlet; ++t) {
    const uint32_t a = (t % 2) * 3;
    primitives[t] = a | ((a + 1) << 10) | ((a + 2) << 20);
  }
  bind(first_array + 1, {6, 0, kFlightMeshlet, 0});
  bind(first_array + 2, std::vector<uint32_t>(std::begin(vertex), std::end(vertex)));
  bind(first_array + 3, primitives);
  {
    std::vector<uint32_t> xyz(12271616), pairs(elements, 0x3c003800u);
    for (auto v : vertex) {
      xyz[v * 3] = x(v);
      pairs[v * 2] = uv(v);
    }
    bind(first_array + 4, xyz);
    bind(first_array + 5, pairs);
  }
  std::vector<uint8_t> bytes;
  if (!MixedDecodes(gpu, heap, game, survey, expected, false, false, bytes, Probe::kFlight) ||
      !MixedDecodes(gpu, heap, game, survey, expected, true, false, bytes, Probe::kFlight))
    return false;
  const size_t total = expected.meshlet[0].triangles + kFlightTriangles;
  if (bytes.size() != total * 96) return false;
  for (size_t t = 0; t < kFlightTriangles; ++t) {
    for (uint32_t k = 0; k < 3; ++k) {
      const uint32_t v = vertex[(t % kFlightMeshlet % 2) * 3 + k];
      const size_t i = (t + expected.meshlet[0].triangles) * 3 + k;
      const uint32_t want = uv(v), pos[3] = {x(v), 0, 0};
      if (memcmp(bytes.data() + i * 12, pos, sizeof(pos)) || memcmp(bytes.data() + total * 36 + 4 * i, &want, 4))
        return false;
    }
  }
  return true;
}

// Simulate a stream update after the recorded Size results. Only the second group's UV bytes change.
// The heap, dimensions, control point fingerprint and request remain identical. All prior GPU work is complete.
bool ReplaceUvs(Gpu& gpu, ID3D12DescriptorHeap* heap, const ff7rt::survey::GameBindings& game, ID3D12Resource* survey,
                const Expected& expected, const View& view, ID3D12Resource* stream,
                const std::vector<uint8_t>& original, bool stale, std::vector<uint8_t> reference) {
  constexpr uint32_t marker = 0x38003400;  // (0.25, 0.5) in half precision
  // MixedDecodes appends positions then UVs for pass 0 and again for the skipped replay.
  // Preserve every position, group 0 and the replay. A stale meshlet must still give zero UVs.
  const size_t total = expected.meshlet[0].triangles + expected.meshlet[1].triangles + (stale ? 1u : 0u);
  const size_t end = total * (36 + 12);
  if (reference.size() != 2 * end || size_t{view.first} + view.count > original.size() / sizeof(marker)) return false;
  const size_t begin = total * 36 + expected.meshlet[0].triangles * 12;
  bool changed = false;
  for (size_t i = begin; i + 4 <= end; i += 4) {
    const uint32_t want = stale ? 0u : marker;
    changed |= memcmp(reference.data() + i, &want, 4) != 0;
    memcpy(reference.data() + i, &want, 4);
  }
  void* mapped = nullptr;
  D3D12_RANGE no_read = {};
  if (FAILED(stream->Map(0, &no_read, &mapped))) return false;
  auto* start = static_cast<uint32_t*>(mapped) + view.first;
  std::fill_n(start, view.count, marker);
  stream->Unmap(0, nullptr);

  const bool matched = MixedDecodes(gpu, heap, game, survey, expected, true, stale, reference);
  if (FAILED(stream->Map(0, &no_read, &mapped))) return false;
  memcpy(mapped, original.data(), original.size());
  stream->Unmap(0, nullptr);
  return matched && (changed == !stale);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: survey_test <folder written by export_survey_reference.py> [--gbv]\n");
    return 2;
  }
  const std::filesystem::path root = argv[1];
  const bool gbv = argc > 2 && std::string(argv[2]) == "--gbv";
  const bool timing = argc > 2 && std::string(argv[2]) == "--time";
  // --poison (after --gbv): leave the culling pass's mesh infos of group 1 uninitialized although the dispatch
  // references it, to see GPU-based validation report the read (the test must then FAIL).
  const bool poison = argc > 3 && std::string(argv[3]) == "--poison";
  Gpu gpu;
  if (!gpu.Init(gbv, !timing)) return 2;
  ID3D12QueryHeap* queries = nullptr;
  ID3D12Resource* stamps = nullptr;
  UINT64 frequency = 1;
  constexpr uint32_t kTimedInARow = 10;
  if (timing) {
    D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * (kTimedInARow + 1), 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    stamps = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 8 * 2 * (kTimedInARow + 1), D3D12_RESOURCE_FLAG_NONE);
    gpu.queue()->GetTimestampFrequency(&frequency);
  }
  std::string error;
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (!ff7rt::survey::Initialize(gpu.device, &error, true)) {
    std::printf("Initialize failed: %s\n", error.c_str());
    return 1;
  }

  D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4096,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  ID3D12DescriptorHeap* heap = nullptr;
  gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  uint32_t next_descriptor = 0;

  std::map<std::string, ID3D12Resource*> buffers;
  std::map<std::string, std::vector<uint8_t>> buffer_bytes;
  ID3D12Resource* survey = gpu.Uav(kRejections + kRejectionBytes);
  constexpr uint32_t kArenaBytes = 256u << 20;  // the base pass's arrays are 62 MB for these two groups
  ID3D12Resource* arena = gpu.Uav(kArenaBytes);
  std::vector<ID3D12Resource*> keep;
  int failures = 0;
  std::map<uint32_t, uint64_t> fingerprints_seen;  // element -> fingerprint, across kinds
  uint32_t arena_used = 4096;                      // status words first
  uint32_t status_words = 0;

  const struct {
    const char* name;
    PassKind kind;
  } kinds[] = {{"culling", PassKind::kCulling},
               {"lod", PassKind::kLod},
               {"meshlet", PassKind::kMeshlet},
               {"base", PassKind::kBase}};
  int slot = 0;
  for (const auto& k : kinds) {
    std::vector<View> views;
    Expected expected;
    if (!LoadKind(root / k.name, &views, &expected)) {
      std::printf("%s: no data\n", k.name);
      return 2;
    }
    size_t resource_count = 0;
    const ff7rt::PassResource* resources = ff7rt::PassResources(k.kind, &resource_count);
    const uint32_t arrays = ff7rt::survey::ArrayCount(k.kind);
    const uint32_t first_array = ff7rt::FirstArrayResource(k.kind);  // the control points

    // The tables: one region per resource, 64 descriptors for an array (only the dumped groups written).
    ff7rt::survey::GameBindings game;
    game.kind = k.kind;
    if (k.kind == PassKind::kBase) game.uv_sets = ff7rt::mesh_views::UvSets(k.kind, "1ba4e94389b0a05a5cb63efe88262ba4");
    std::vector<uint32_t> table_start(resource_count);
    for (size_t r = 0; r < resource_count; ++r) {
      table_start[r] = next_descriptor;
      next_descriptor += resources[r].array ? ff7rt::survey::kElements : 1;
      game.tables[r] = {heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64{table_start[r]} * increment};
    }
    std::map<std::pair<uint32_t, uint32_t>, const View*> by_slot;
    const auto bind = [&](const View& v) {
      if (buffers.count(v.path) == 0) {
        buffer_bytes[v.path] = ff7rt::test::ReadCaptureBuffer(v.path);
        buffers[v.path] = gpu.Upload(buffer_bytes[v.path]);
      }
      D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
      srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Format = v.type == "u32"     ? DXGI_FORMAT_R32_UINT
                   : v.type == "u32x2" ? DXGI_FORMAT_R32G32_UINT
                   : v.type == "f32"   ? DXGI_FORMAT_R32_FLOAT
                   : v.type == "f16x2" ? DXGI_FORMAT_R16G16_FLOAT
                                       : DXGI_FORMAT_UNKNOWN;
      srv.Buffer.FirstElement = v.first;
      srv.Buffer.NumElements = v.count;
      srv.Buffer.StructureByteStride = srv.Format == DXGI_FORMAT_UNKNOWN ? ElementSize(v.type) : 0;
      D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
      cpu.ptr += size_t{table_start[v.resource] + v.element} * increment;
      if (!(poison && k.kind == PassKind::kCulling && v.resource == 4 && v.element == 1))
        gpu.device->CreateShaderResourceView(buffers[v.path], &srv, cpu);
    };
    for (const View& v : views) {
      bind(v);
      by_slot[{v.resource, v.element}] = &v;
    }
    const std::vector<uint8_t> globals = ff7rt::test::ReadCaptureBuffer(root / k.name / "globals.bin");
    ID3D12Resource* globals_buffer = gpu.Upload(globals);
    keep.push_back(globals_buffer);
    game.globals = globals_buffer->GetGPUVirtualAddress();
    if (k.kind == PassKind::kBase ||
        k.kind == PassKind::kCulling) {  // their groups buffers (the culling pass: origins)
      ID3D12Resource* groups = gpu.Upload(ff7rt::test::ReadCaptureBuffer(root / k.name / "groups.bin"));
      keep.push_back(groups);
      game.groups = groups->GetGPUVirtualAddress();
    }

    // Requests: every array of each referenced group, then three that must fail in their own way.
    std::vector<uint8_t> requests(ff7rt::survey::kRequestBytes * ff7rt::survey::kMaxRequests);
    struct Copy {
      uint32_t element, array, destination, bytes;
    };
    std::vector<Copy> copies;
    std::vector<uint32_t> want_status, request_words;
    struct Request {
      uint64_t fingerprint;
      uint32_t mask, status_word, destinations[5], counts[5];
    };
    std::vector<Request> written;
    uint32_t request_count = 0;
    // The requests with tickets ticket_base + r, as the capture writes them.
    const auto write_requests = [&](uint32_t ticket_base) {
      for (uint32_t r = 0; r < request_count; ++r) {
        const Request& q = written[r];
        ff7rt::survey::WriteRequest(requests.data() + size_t{r} * ff7rt::survey::kRequestBytes, q.fingerprint, q.mask,
                                    q.status_word, ticket_base + r, q.destinations, q.counts);
      }
    };
    const auto add_request = [&](uint64_t fingerprint, uint32_t element, bool real, uint32_t expected_status,
                                 uint32_t count_delta, bool outside) {
      uint32_t destinations[5] = {}, counts[5] = {};
      for (uint32_t a = 0; a <= arrays; ++a) {
        const View* v = by_slot.count({first_array + a, element}) ? by_slot[{first_array + a, element}] : nullptr;
        const uint32_t n = v != nullptr ? v->count : 0;
        const uint32_t bytes = n * ff7rt::survey::DwordsPerElement(k.kind, a) * 4;
        counts[a] = n + (a == 1 ? count_delta : 0);
        destinations[a] = outside ? kArenaBytes - 16 : arena_used;
        if (real) copies.push_back({element, a, arena_used, bytes});
        if (!outside) arena_used += (bytes + 255) & ~255u;
      }
      const uint32_t status_word = (status_words++) * 4;
      Request q = {fingerprint, (1u << (arrays + 1)) - 1, status_word, {}, {}};
      memcpy(q.destinations, destinations, sizeof(destinations));
      memcpy(q.counts, counts, sizeof(counts));
      written.push_back(q);
      want_status.push_back(expected_status);
      request_words.push_back(status_word);
      ++request_count;
    };
    for (const auto& [e, x] : expected.elements) {
      const View* cp = by_slot[{first_array, e}];
      const std::vector<uint8_t>& bytes = buffer_bytes[cp->path];
      const uint64_t fp = ff7rt::survey::Fingerprint(bytes.data() + size_t{cp->first} * 32, cp->count, 32);
      if (fp != x.fingerprint) {
        std::printf("  %s element %u: the CPU fingerprint %016llx is not Python's %016llx\n", k.name, e,
                    static_cast<unsigned long long>(fp), static_cast<unsigned long long>(x.fingerprint));
        ++failures;
      }
      add_request(fp, e, true, ff7rt::survey::kCopied, 0, false);
    }
    const uint64_t first_fp = expected.elements.begin()->second.fingerprint;
    add_request(first_fp ^ 0x5A5A5A5A5A5A5A5Aull, 0, false, ff7rt::survey::kNotHere, 0, false);
    add_request(first_fp, expected.elements.begin()->first, false, ff7rt::survey::kSizesDiffer, 1, false);
    add_request(first_fp, expected.elements.begin()->first, false, ff7rt::survey::kOutOfArena, 0, true);
    constexpr uint32_t kTickets = 100;  // run 1's tickets; run 3 gives the same status words new ones
    write_requests(kTickets);
    ID3D12Resource* request_buffer = gpu.Upload(requests);
    keep.push_back(request_buffer);

    // Run 1: survey and copies. Run 2 after scribbling over the first copy: done requests must be skipped.
    const auto run = [&](int record, uint32_t watches = 0) {
      ff7rt::survey::Outputs out;
      out.survey = survey->GetGPUVirtualAddress();
      out.survey_offset = record * ff7rt::survey::kRecordStride;
      out.arena = arena->GetGPUVirtualAddress();
      out.arena_bytes = kArenaBytes;
      out.requests = request_buffer->GetGPUVirtualAddress();
      out.request_count = request_count;
      out.watch_count = watches;
      out.residency_offset = kRejections;
      out.residency_bytes = kRejectionBytes;
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &heap);
        ff7rt::survey::Record(list, game, out);
      });
      std::vector<uint8_t> bytes = gpu.Read(survey, size_t{ff7rt::survey::kRecordStride} * (record + 1));
      ff7rt::survey::SurveyRecord parsed;
      ff7rt::survey::Parse(bytes.data() + static_cast<size_t>(record) * ff7rt::survey::kRecordStride, request_count,
                           &parsed);
      return parsed;
    };
    std::fprintf(stderr, "%s: running\n", k.name);
    const ff7rt::survey::SurveyRecord first = run(slot * 2);
    std::fprintf(stderr, "%s: ran\n", k.name);
    int wrong = 0;
    const auto check = [&](bool ok, const std::string& what) {
      if (!ok && ++wrong <= 6) std::printf("  %s: %s\n", k.name, what.c_str());
    };
    check(first.kind == k.kind, "kind");
    check(first.work_count == expected.work && first.scanned == expected.scanned,
          "work " + std::to_string(first.work_count) + " scanned " + std::to_string(first.scanned));
    for (uint32_t e = 0; e < ff7rt::survey::kElements; ++e) {
      const ff7rt::survey::ElementInfo& got = first.elements[e];
      const auto want = expected.elements.find(e);
      if (want == expected.elements.end()) {
        check(!got.referenced && got.fingerprint == 0 && got.count[0] == 0,
              "element " + std::to_string(e) + " not referenced but described");
        continue;
      }
      check(got.referenced, "element " + std::to_string(e) + " not marked");
      check(got.fingerprint == want->second.fingerprint, "element " + std::to_string(e) + " fingerprint");
      for (uint32_t a = 0; a <= arrays; ++a)
        check(a < want->second.counts.size() && got.count[a] == want->second.counts[a] &&
                  got.stride[a] == want->second.strides[a],
              "element " + std::to_string(e) + " array " + std::to_string(a) + " size " + std::to_string(got.count[a]) +
                  "/" + std::to_string(got.stride[a]));
      if (k.kind == PassKind::kBase || k.kind == PassKind::kCulling)
        check(memcmp(got.origin, want->second.origin, 12) == 0, "origin");
      if (fingerprints_seen.count(e) != 0) check(fingerprints_seen[e] == got.fingerprint, "fingerprint across kinds");
      fingerprints_seen[e] = got.fingerprint;
    }
    for (uint32_t r = 0; r < request_count; ++r)
      check(first.request_status[r] == want_status[r],
            "request " + std::to_string(r) + " status " + std::to_string(first.request_status[r]));
    const std::vector<uint8_t> arena_bytes = gpu.Read(arena, arena_used);
    for (const Copy& c : copies) {
      const View* v = by_slot[{first_array + c.array, c.element}];
      const uint8_t* source = buffer_bytes[v->path].data() + size_t{v->first} * ElementSize(v->type);
      check(memcmp(arena_bytes.data() + c.destination, source, c.bytes) == 0,
            "copy of element " + std::to_string(c.element) + " array " + std::to_string(c.array));
    }
    for (uint32_t r = 0; r < request_count; ++r) {
      uint32_t word;
      memcpy(&word, arena_bytes.data() + request_words[r], 4);
      check(word == (want_status[r] == ff7rt::survey::kCopied ? kTickets + r : 0u), "status word " + std::to_string(r));
    }
    // Scribble over the first copy, run again: the done requests must be skipped and leave it alone.
    std::vector<uint8_t> scribble(256, 0xEE);
    ID3D12Resource* scribble_buffer = gpu.Upload(scribble);
    keep.push_back(scribble_buffer);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(arena, copies[0].destination, scribble_buffer, 0, 256);
    });
    const ff7rt::survey::SurveyRecord second = run(slot * 2 + 1);
    for (uint32_t r = 0; r < request_count; ++r) {
      const uint32_t want = want_status[r] == ff7rt::survey::kCopied ? ff7rt::survey::kAlreadyDone : want_status[r];
      check(second.request_status[r] == want,
            "second run request " + std::to_string(r) + " status " + std::to_string(second.request_status[r]));
    }
    const std::vector<uint8_t> after = gpu.Read(arena, size_t{copies[0].destination} + 256);
    check(std::all_of(after.begin() + copies[0].destination, after.end(), [](uint8_t b) { return b == 0xEE; }),
          "a done request copied again");
    // Run 3: the same status words for new requests (new tickets), as when the capture recycles them: every request
    // must run again as in run 1, the scribbled copy copied again, and the words hold the new tickets.
    write_requests(kTickets + 1000);
    // With watches on two groups being built (culling pass): one whose resident mips are as in the copy it was cut
    // from, and one that has lost a mip of its since, its watch the last, past the first 64 threads'. The first's word
    // stays as it was; the other's gets its ticket, which the base test below meets with an old and a new one.
    constexpr uint32_t kWatches = 96;
    uint32_t watch_count = 0;
    ff7rt::survey::ResidencyWatch watches[kWatches] = {};
    std::vector<uint32_t> mips;  // element 1's, as the game has them
    uint32_t older_at = 0;       // ... as an older copy had them, in the arena
    const auto watch = [&](const std::function<uint32_t(size_t, uint32_t)>& older) {
      std::vector<uint32_t> copy(mips.size());
      for (size_t m = 0; m < mips.size(); ++m) copy[m] = older(m, mips[m]);
      ID3D12Resource* copy_buffer = gpu.Upload(copy);
      keep.push_back(copy_buffer);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(arena, older_at, copy_buffer, 0, 4 * copy.size());
      });
      requests.resize(ff7rt::survey::kWatchOffset + sizeof(watches));
      memcpy(requests.data() + ff7rt::survey::kWatchOffset, watches, sizeof(watches));
      watch_count = kWatches;
    };
    const auto refused = [&](uint32_t word) {
      return reinterpret_cast<const uint32_t*>(gpu.Read(survey, kRejections + kRejectionBytes).data() +
                                               kRejections)[word];
    };
    size_t lost_one = 0;
    if (k.kind == PassKind::kCulling) {
      check(first.least_size > 0 && memcmp(&first.least_size, globals.data() + 140, 4) == 0,
            "the least size on screen " + std::to_string(first.least_size));
      const View* v = by_slot[{first_array + 3, 1}];
      const auto* live = reinterpret_cast<const uint32_t*>(buffer_bytes[v->path].data()) + v->first;
      mips.assign(live, live + v->count);
      lost_one = std::find_if(mips.begin(), mips.end(), [](uint32_t mip) { return mip != 0; }) - mips.begin();
      check(lost_one < mips.size(), "no mesh of element 1 that could have lost a mip");
      older_at = arena_used;
      arena_used += (v->count * 4 + 255) & ~255u;
      uint32_t same_at = 0;
      for (const Copy& c : copies)
        if (c.element == 0 && c.array == 3) same_at = c.destination;
      watches[0] = {first.elements[0].fingerprint, same_at, by_slot[{first_array + 3, 0}]->count, 0, 1};
      watches[1] = {0, older_at, v->count, 0, 1};  // no group of this pass
      watches[95] = {first.elements[1].fingerprint, older_at, v->count, 31 * 4, kRejectedTicket};
      watch([&](size_t m, uint32_t mip) { return m == lost_one ? mip - 1 : mip + uint32_t(m % 2); });
    }
    request_buffer = gpu.Upload(requests);
    keep.push_back(request_buffer);
    const ff7rt::survey::SurveyRecord third = run(slot * 2 + 1, watch_count);
    for (uint32_t r = 0; r < request_count; ++r)
      check(third.request_status[r] == want_status[r],
            "recycled word, request " + std::to_string(r) + " status " + std::to_string(third.request_status[r]));
    const std::vector<uint8_t> again = gpu.Read(arena, arena_used);
    for (const Copy& c : copies) {
      const View* v = by_slot[{first_array + c.array, c.element}];
      const uint8_t* source = buffer_bytes[v->path].data() + size_t{v->first} * ElementSize(v->type);
      check(memcmp(again.data() + c.destination, source, c.bytes) == 0,
            "recycled word: copy of element " + std::to_string(c.element) + " array " + std::to_string(c.array));
    }
    for (uint32_t r = 0; r < request_count; ++r) {
      uint32_t word;
      memcpy(&word, again.data() + request_words[r], 4);
      check(word == (want_status[r] == ff7rt::survey::kCopied ? kTickets + 1000 + r : 0u),
            "recycled status word " + std::to_string(r));
    }
    if (k.kind == PassKind::kCulling) {
      const auto watched = [&](const ff7rt::survey::SurveyRecord& r, uint32_t lost, const char* what) {
        check(r.elements[0].watched && r.elements[0].lost == 0 && r.elements[1].watched && r.elements[1].lost == lost,
              std::string(what) + ": meshes that lost their mip " + std::to_string(r.elements[1].lost));
        for (uint32_t e = 2; e < ff7rt::survey::kElements; ++e)
          check(!r.elements[e].watched && r.elements[e].lost == 0, std::string(what) + ": a group nobody watches");
      };
      const auto again_with = [&](const std::function<uint32_t(size_t, uint32_t)>& older) {
        watch(older);
        request_buffer = gpu.Upload(requests);
        keep.push_back(request_buffer);
        return run(slot * 2 + 1, watch_count);
      };
      check(third.elements[1].mips_hash == first.elements[1].mips_hash, "the mips' hash with a watch");
      watched(third, 1, "a mip lost");
      check(refused(0) == 0 && refused(31) == kRejectedTicket,
            "the words of an unchanged group and one that lost a mip");
      // Every mesh finer since, and then a table of another size, all of whose mips are lost; no decode on offer there.
      watches[95].status_word = 30 * 4;
      watches[95].ticket = kRejectedTicket + 1;
      watched(again_with([](size_t, uint32_t mip) { return mip + 1; }), 0, "mips only finer");
      check(refused(30) == 0, "the word of a group with finer mips");
      watches[95].status_word = ff7rt::survey::ResidencyWatch::kNoDecode;
      watches[95].meshes -= 1;
      watched(again_with([](size_t, uint32_t mip) { return mip; }), static_cast<uint32_t>(mips.size()), "another size");
      check(refused(30) == 0 && refused(31) == kRejectedTicket, "words with no decode on offer");
    } else {
      check(first.least_size == 0, "a least size in a pass that has none");
    }
    std::printf("%-8s work %u, scanned %u, groups referenced %zu, requests %u: %s\n", k.name, first.work_count,
                first.scanned, expected.elements.size(), request_count, wrong == 0 ? "ok" : "WRONG");
    if (k.kind == PassKind::kBase) {
      // Track a descriptor replacement, buffer address reuse, expiration between submit and
      // readback, a short view and byte offsets. A recycled handle must not revive the old view.
      ff7rt::mesh_views::Registry registry;
      ff7rt::mesh_views::Trace trace;
      trace.uv_sets = game.uv_sets;
      ff7rt::mesh_views::Handles handles{};
      handles[0] = 10;
      handles[ff7rt::mesh_views::kCount] = 20;
      registry.Create(123, 4096);
      registry.Create(456, 2048, 0x100000000ull, true);
      registry.Bind(10, 123, DXGI_FORMAT_R32_FLOAT, 16, 1200);
      registry.Bind(20, 456, DXGI_FORMAT_R16G16_FLOAT, 48, UINT64_MAX);
      registry.Read(handles, trace.draw);
      check(trace.draw[ff7rt::mesh_views::kCount].sparse &&
                trace.draw[ff7rt::mesh_views::kCount].address == 0x100000000ull,
            "sparse backing");
      check(trace.draw[ff7rt::mesh_views::kCount].Elements(DXGI_FORMAT_R16G16_FLOAT) == 500, "remaining view bytes");
      registry.Destroy(456);
      registry.Create(456, 4096);
      registry.Read(handles, trace.replay);
      registry.Submit(trace);
      check(!trace.live_at_submit[ff7rt::mesh_views::kCount], "buffer address reused without rebinding");
      registry.Bind(20, 456, DXGI_FORMAT_R16G16_FLOAT, 0, 396);
      registry.Read(handles, trace.replay);
      registry.Submit(trace);
      registry.Destroy(456);
      const auto report = registry.Describe(trace, 0, {~0u, 100, 100, 42}, 300);
      check(report.find("changed from") != std::string::npos &&
                report.find("live 1/0 vertices 99 short") != std::string::npos &&
                report.find("live 1/1 vertices 100") != std::string::npos,
            "view lifetime and extent");
      // Kalm's R32 and RG16 SRVs both report typed counts. The GPU measures only R32.
      registry.Create(123, 9371648);
      registry.Create(456, 3145728);
      registry.Bind(10, 123, DXGI_FORMAT_R32_FLOAT, 0, 2342912);
      registry.Bind(20, 456, DXGI_FORMAT_R16G16_FLOAT, 0, 786432);
      registry.Read(handles, trace.draw);
      trace.replay = trace.draw;
      registry.Submit(trace);
      const auto kalm = registry.Describe(trace, 0, {~0u, 700000, 700000, 42}, 2342912);
      check(kalm.find("vertices 780970 uv") != std::string::npos && kalm.ends_with("vertices 786432"),
            "typed descriptor counts calibrated by GPU");
      trace.uv_sets = 2;
      check(registry.Describe(trace, 0, {~0u, 700000, 700000, 42}, 2342912).ends_with("vertices 393216 short"),
            "two pairs per vertex in the live view diagnostic");
      const auto wrong_size = registry.Describe(trace, 0, {~0u, 1, 1, 42}, 12345);
      check(wrong_size.find("GPU size mismatch") != std::string::npos, "unmatched position size");
      auto& uv_view = trace.replay[ff7rt::mesh_views::kCount];
      uv_view.raw_size++;
      check(!uv_view.Elements(DXGI_FORMAT_R16G16_FLOAT, true), "typed view exceeds allocation");
      uv_view.raw_size = 100;
      uv_view.offset = 4;
      check(!uv_view.Elements(DXGI_FORMAT_R16G16_FLOAT, true), "unverified typed offset");
      // Copy-only lists, command list reset and resource handle reuse are different lifetimes.
      {
        using namespace ff7rt::mesh_views;
        Registry streams;
        Recording graphics, copy;
        Trace observation;
        observation.mesh_digest = {0x0123456789abcdefull, 0xffeeddccbbaa9988ull};
        check(ShaderId(observation.mesh_digest) == "efcdab89674523018899aabbccddeeff",
              "original mesh shader byte order");
        streams.Create(1, 2048, 0, true, true, 0x40);
        streams.Create(2, 4096, 0, true, true);
        streams.Create(3, 4096);
        streams.Bind(10, 1, DXGI_FORMAT_R32_FLOAT, 0, 512);
        streams.Bind(20, 2, DXGI_FORMAT_R16G16_FLOAT, 0, 1024);
        streams.Read(handles, observation.draw, &graphics, &observation);
        streams.Barrier(graphics, 2, 0x40, 0x400);
        streams.Copy(&copy, Transfer::kRegion, 3, 0, 2, 128, 512);
        streams.Execute(copy, 55, 4);
        streams.Copy(&graphics, Transfer::kWhole, 1, 0, 2, 0, UINT64_MAX);
        streams.Barrier(graphics, 3, 0, 0x40);  // not sparse
        streams.Read(handles, observation.replay, &graphics, &observation);
        streams.Execute(graphics, 66, 1);
        streams.Execute(graphics, 66, 1);
        streams.Destroy(2);
        streams.Create(2, 4096, 0, true, true);
        copy = {};
        streams.Copy(&copy, Transfer::kRegion, 3, 0, 2, 0, 512);
        std::vector<Event> events;
        const auto window = streams.Drain(events);
        check(window.count == 12 && window.transfers == 3 && window.barriers == 2 && !window.dropped &&
                  events[2].recording == observation.recording && events[2].action == Action::kBarrier &&
                  events[2].stamp > observation.draw_stamp && events[2].a == 0x40 && events[2].b == 0x400 &&
                  events[3].recording != observation.recording && events[3].recording == events[4].recording &&
                  events[3].a == 128 && events[3].b == 512 && events[4].action == Action::kSubmit &&
                  events[5].action == Action::kSource && events[5].b == 2048 &&
                  events[6].action == Action::kDestination && events[6].b == 4096 &&
                  events[6].stamp < observation.replay_stamp && observation.replay_stamp < events[7].stamp &&
                  events[7].recording == events[8].recording && events[9].action == Action::kDestroy &&
                  events[11].recording != events[3].recording && events[11].generation != events[3].generation,
              "sparse stream chronology and generation");
        const auto next_window = streams.Drain(events);
        check(next_window.number == window.number + 1 && next_window.watermark == window.watermark && events.empty() &&
                  !next_window.transfers && !next_window.barriers,
              "transfer window boundary");
      }
      // Recover the two fixture meshlets' indices from CPU bytes, independent of both
      // production shaders. The last two vertices of each stream occur in these triangles.
      std::vector<uint32_t> indices;
      uint32_t vertices[2] = {};
      for (uint32_t e : {0u, 1u}) {
        const auto word = [&](uint32_t array, uint32_t index) {
          const auto& v = *by_slot.at({first_array + array, e});
          const auto& bytes = buffer_bytes.at(v.path);
          uint32_t value;
          const size_t offset = size_t{v.first} * ElementSize(v.type) + 4ull * index;
          if (offset + 4 > bytes.size()) throw std::out_of_range("fixture meshlet");
          memcpy(&value, bytes.data() + offset, 4);
          return value;
        };
        const uint32_t unique = word(1, 1), primitives = word(1, 3);
        auto& ref = expected.meshlet[e];
        ref.triangles = word(1, 2);
        if (ref.triangles == 0 || ref.triangles > 256) throw std::out_of_range("fixture meshlet triangle count");
        const auto start = indices.size();
        for (uint32_t t = 0; t < ref.triangles; ++t) {
          const uint32_t packed = word(3, primitives + t);
          for (uint32_t shift : {0u, 10u, 20u}) indices.push_back(word(2, unique + ((packed >> shift) & 1023u)));
        }
        ref.Read(indices.data() + start);
        vertices[e] = ref.end;
        check(ref.first < ref.end && ref.end <= ff7rt::survey::kOwnedUvCount / 2, "meshlet vertex range");
      }
      // Each UV0 identifies its vertex. UV1 and the padding before the view are traps.
      const auto uv0 = [](uint32_t v) { return 0x34002000u | (v & 4095u) | ((v >> 12) << 16); };
      const uint32_t resource = first_array + arrays + 1;
      using ff7rt::mesh_views::UvSets;
      constexpr auto dual = UvSets(PassKind::kBase, "d90173eec359f8697a78aa9eda16aa4a");
      static_assert(dual == 2 && UvSets(PassKind::kBase, "02fee41a3fe1dd139a7688e274a1609b") == 1);
      static_assert(UvSets(PassKind::kShadowMesh, "3647f893c70872e68e8279f4c8f43b0d") == 1 &&
                    UvSets(PassKind::kShadowMesh, "935e35d0c71bb53159635347b5ca48ca") == 1 &&
                    UvSets(PassKind::kShadowMesh, "d90173eec359f8697a78aa9eda16aa4a") == 0);
      check(game.uv_sets == 1, "fixture shader has one UV");
      std::vector<uint8_t> reference_positions;
      const auto test_layout = [&](uint32_t sets, uint32_t trim) {
        auto draw = game;
        draw.uv_sets = sets;
        if (sets == 0) {
          // No initialized UV descriptors. Even a dimension query here must fail GBV.
          draw.tables[resource].ptr += 2ull * increment;
        } else {
          for (uint32_t e : {0u, 1u}) {
            View view = *by_slot.at({resource, e});
            view.first = 4;
            view.count = vertices[e] * sets - trim;
            view.path = "synthetic_uv_" + std::to_string(e) + "_" + std::to_string(sets);
            if (!buffers.contains(view.path)) {
              std::vector<uint32_t> pairs(view.first + vertices[e] * sets, 0x3c003800u);
              for (uint32_t v = 0; v < vertices[e]; ++v) pairs[view.first + v * sets] = uv0(v);
              buffers[view.path] = gpu.Upload(pairs);
            }
            bind(view);
          }
        }
        std::vector<uint8_t> bytes;
        if (!MixedDecodes(gpu, heap, draw, survey, expected, false, false, bytes) ||
            !MixedDecodes(gpu, heap, draw, survey, expected, true, false, bytes))
          return false;
        const size_t pos_bytes = indices.size() * 12;
        if (bytes.size() != indices.size() * 32) return false;
        if (reference_positions.empty()) reference_positions.assign(bytes.begin(), bytes.begin() + pos_bytes);
        if (!std::equal(reference_positions.begin(), reference_positions.end(), bytes.begin())) return false;
        uint32_t boundary[2][2] = {};
        for (size_t i = 0; i < indices.size(); ++i) {
          const size_t e = i < 3 * expected.meshlet[0].triangles ? 0 : 1;
          const uint32_t v = indices[i];
          if (v >= vertices[e]) return false;
          if (v + 2 >= vertices[e]) ++boundary[e][vertices[e] - 1 - v];
          // Each trim case cuts just the last vertex, including a final UV0 without UV1.
          const uint32_t want = sets && (!trim || v + 1 < vertices[e]) ? uv0(v) : 0u;
          if (memcmp(bytes.data() + pos_bytes + 4 * i, &want, 4)) return false;
        }
        if (sets == 2 && !trim &&
            !MixedDecodes(gpu, heap, draw, survey, expected, true, false, bytes, Probe::kNormal, true, true))
          return false;
        return boundary[0][0] && boundary[0][1] && boundary[1][0] && boundary[1][1];
      };
      check(test_layout(1, 0), "single UV0");
      check(test_layout(1, 1), "missing last UV0");
      check(test_layout(dual, 0), "two UV sets, even elements only");
      check(test_layout(dual, 1), "incomplete last pair of UV sets");
      check(test_layout(dual, 2), "missing last pair of UV sets");
      // A large index would wrap to element 2 if doubled before the bounds check.
      // Give the second group valid positions and UV descriptors but no valid indices.
      const View& unique = *by_slot.at({first_array + 2, 1});
      View invalid = unique;
      invalid.path = "synthetic_invalid_indices";
      buffers[invalid.path] = gpu.Upload(std::vector<uint32_t>(invalid.first + invalid.count, 0x80000001u));
      bind(invalid);
      auto two = game;
      two.uv_sets = dual;
      std::vector<uint8_t> overflow;
      check(MixedDecodes(gpu, heap, two, survey, expected, false, false, overflow, Probe::kMissingPositions) &&
                MixedDecodes(gpu, heap, two, survey, expected, true, false, overflow, Probe::kMissingPositions),
            "invalid vertex cannot wrap to valid UV0");
      bind(unique);
      const auto synthetic = [&](uint32_t table, const std::vector<uint32_t>& words) {
        View v = *by_slot.at({table, 1});
        v.first = 0;
        v.count = static_cast<uint32_t>(words.size() * 4 / ElementSize(v.type));
        v.path = "flight_" + std::to_string(table);
        buffers[v.path] = gpu.Upload(words);
        bind(v);
      };
      check(FlightUvs(gpu, heap, two, survey, expected, first_array, synthetic), "Chapter 12 synthetic dual UVs");
      for (uint32_t table = first_array + 1; table <= resource; ++table) bind(*by_slot.at({table, 1}));
      constexpr auto unknown = UvSets(PassKind::kBase, "d90173eec359f8697a78aa9eda16aa4b");
      static_assert(unknown == 0);
      check(test_layout(unknown, 0), "unknown shader skips UVs");
      for (uint32_t e : {0u, 1u}) bind(*by_slot.at({resource, e}));

      bool mixed = true;
      for (bool stale : {false, true}) {
        std::vector<uint8_t> reference;
        mixed &= MixedDecodes(gpu, heap, game, survey, expected, false, stale, reference);
        mixed &= MixedDecodes(gpu, heap, game, survey, expected, true, stale, reference);
        mixed &= MixedDecodes(gpu, heap, game, survey, expected, true, stale, reference, Probe::kNormal, true);
        mixed &= MixedDecodes(gpu, heap, game, survey, expected, true, stale, reference, Probe::kNormal, true, true);
        const View* uv = by_slot.at({first_array + arrays + 1, 1});
        check(uv->type == "f16x2" && ReplaceUvs(gpu, heap, game, survey, expected, *uv, buffers.at(uv->path),
                                                buffer_bytes.at(uv->path), stale, reference),
              stale ? "replacement UVs leaked into stale triangles" : "replacement UVs on valid triangles");
      }
      // A vertex can fit the UV view even when the position stream is shorter. Model that
      // with the second group's actual indices and UVs but no complete position triples.
      const View& positions = *by_slot.at({first_array + arrays, 1});
      View short_view = positions;
      short_view.count = 2;
      bind(short_view);
      std::vector<uint8_t> missing;
      const bool together =
          MixedDecodes(gpu, heap, game, survey, expected, false, false, missing, Probe::kMissingPositions);
      const bool split =
          MixedDecodes(gpu, heap, game, survey, expected, true, false, missing, Probe::kMissingPositions);
      check(MixedDecodes(gpu, heap, game, survey, expected, true, false, missing, Probe::kMissingPositions, true, true),
            "owned UVs skip missing positions");
      bind(positions);
      check(together, "combined decode read UVs without positions");
      check(split, "split decode read UVs without positions");
      std::vector<uint8_t> hole;
      check(MixedDecodes(gpu, heap, game, survey, expected, false, false, hole, Probe::kHole) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, hole, Probe::kHole),
            "missing run rejected as stale without reading uninitialized indices");
      std::vector<uint8_t> tiles;
      check(MixedDecodes(gpu, heap, game, survey, expected, false, false, tiles, Probe::kTiles) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, tiles, Probe::kTiles),
            "UV tile reuse and partial final tile, checkpoint matches decode");
      std::vector<uint8_t> rejected;
      check(MixedDecodes(gpu, heap, game, survey, expected, false, false, rejected, Probe::kRejected) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, rejected, Probe::kRejected),
            "residency rejection, untouched output and replay");
      std::vector<uint8_t> outside;
      check(MixedDecodes(gpu, heap, game, survey, expected, false, false, outside, Probe::kOutside) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, outside, Probe::kOutside),
            "a piece past the soup's end refused, untouched output");
      check(MixedDecodes(gpu, heap, game, survey, expected, true, false, tiles, Probe::kTiles, true) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, rejected, Probe::kRejected, true) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, hole, Probe::kHole, true),
            "without UV reads, first tile ranges, tail, rejected and missing runs");
      check(MixedDecodes(gpu, heap, game, survey, expected, true, false, tiles, Probe::kTiles, true, true) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, rejected, Probe::kRejected, true, true) &&
                MixedDecodes(gpu, heap, game, survey, expected, true, false, hole, Probe::kHole, true, true),
            "owned typed UVs, partial second tile, rejected and missing runs");
      check(mixed, "mixed decode requests");
      std::printf(
          "32 requests, two matches, one over 65535 entries, replay skipped, split bytes match including stale: %s\n",
          mixed ? "ok" : "WRONG");
    }
    if (timing) {
      // The survey without requests (as at the surveys of every dispatch): one in a list, then kTimedInARow in one
      // list (each into its own record), averaged over the runs after a warm-up.
      constexpr int kRuns = 21;
      double alone_ms = 0, row_ms = 0, row_each_max = 0;
      for (int r = 0; r < kRuns; ++r) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->SetDescriptorHeaps(1, &heap);
          ff7rt::survey::Outputs out;
          out.survey = survey->GetGPUVirtualAddress();
          out.arena = arena->GetGPUVirtualAddress();
          out.arena_bytes = kArenaBytes;
          out.requests = request_buffer->GetGPUVirtualAddress();
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
          out.survey_offset = 0;
          ff7rt::survey::Record(list, game, out);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
          for (uint32_t i = 0; i < kTimedInARow; ++i) {
            out.survey_offset = (i % 8) * ff7rt::survey::kRecordStride;
            ff7rt::survey::Record(list, game, out);
            list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2 + i);
          }
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2 + kTimedInARow, stamps, 0);
        });
        uint64_t* t = nullptr;
        stamps->Map(0, nullptr, reinterpret_cast<void**>(&t));
        if (r > 0) {
          const double tick_ms = 1000.0 / double(frequency);
          alone_ms += double(t[1] - t[0]) * tick_ms;
          row_ms += double(t[1 + kTimedInARow] - t[1]) * tick_ms / kTimedInARow;
          for (uint32_t i = 0; i < kTimedInARow; ++i)
            row_each_max = std::max(row_each_max, double(t[2 + i] - t[1 + i]) * tick_ms);
        }
        stamps->Unmap(0, nullptr);
      }
      std::printf("%-8s timed: a survey alone %.4f ms, in a row of %u %.4f ms each (the slowest %.4f ms)\n", k.name,
                  alone_ms / (kRuns - 1), kTimedInARow, row_ms / (kRuns - 1), row_each_max);
    }
    failures += wrong;
    ++slot;
  }
  if (queries != nullptr) queries->Release();
  if (stamps != nullptr) stamps->Release();
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = failures == 0 && errors == 0;
  std::printf("fingerprints the same in all kinds; debug layer errors: %llu%s\n%s\n",
              static_cast<unsigned long long>(errors), gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  for (auto& [path, buffer] : buffers) buffer->Release();
  for (ID3D12Resource* r : keep) r->Release();
  survey->Release();
  arena->Release();
  heap->Release();
  ff7rt::survey::Shutdown();
  return pass ? 0 : 1;
}
