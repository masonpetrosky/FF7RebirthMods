// Fake game tables for the offline tests: the views of one dispatch of each environment pass kind
// (tools/export_survey_reference.py: the Kalm chain 2570/2600/2622 and its base pass 11450) laid out in a
// shader-visible heap the way the game's tables are: one table per resource, an array's table one descriptor per
// rendering group with room for 64, every descriptor past the dumped groups left uninitialized (GPU-based validation
// reports any read of one), and the dispatch's constant buffers as root constant buffers. A masked prepass dispatch
// (folder "masked", tools/export_masks_reference.py) is optional: its masks are textures in its MaterialTextures table
// at the slots the frame read ("texture <slot> <dir> <id>" lines of its manifest), the table as long as they need. So
// is the base pass's albedo capture (folder "albedo", tools/export_albedo_reference.py, stage 4): the base pass's
// batch and control points, its pixel shader's MaterialTextures (the base colours and metallic the frame read) and
// MaterialInfosSRVs.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "capture/survey.hpp"
#include "gpu.hpp"
#include "textures.hpp"

namespace ff7rt::test {

struct FakeView {
  uint32_t resource = 0, element = 0, first = 0, count = 0;
  std::string path, type;
};

struct FakeExpectedElement {
  uint64_t fingerprint = 0;
  std::vector<uint32_t> counts, strides;  // per array, the control points first
  uint32_t origin[3] = {};
};

struct FakeExpected {
  uint32_t work = 0, scanned = 0;
  std::map<uint32_t, FakeExpectedElement> elements;
};

inline uint32_t FakeElementSize(const std::string& type) {
  if (type == "u32" || type == "f32" || type == "f16x2") return 4;
  if (type == "u32x2") return 8;
  return static_cast<uint32_t>(std::stoul(type.substr(1)));
}

struct FakeKind {
  const char* name;
  PassKind kind;
  bool optional;
};
// (The LOD pass is optional: the cruise ship's groups whose prefabs have no LOD hierarchy never meet it; the base
// pass and the shadow mesh pass: a group no base pass draws, Kalm's 77104, drawn by a shadow pass.)
constexpr FakeKind kFakeKinds[] = {{"culling", PassKind::kCulling, false}, {"lod", PassKind::kLod, true},
                                   {"meshlet", PassKind::kMeshlet, false}, {"base", PassKind::kBase, true},
                                   {"masked", PassKind::kMasked, true},    {"albedo", PassKind::kAlbedo, true},
                                   {"shadow", PassKind::kShadowMesh, true}};

struct FakeTexture {
  uint32_t slot = 0, id = 0;
  std::string dir;
};

class FakeGame {
 public:
  ID3D12DescriptorHeap* heap = nullptr;
  // The heap's descriptors after the game's tables, for the tests' other descriptors (the characters' and props', the
  // stand-in sun draw's): in game they are all in its one online heap.
  DescriptorArena arena;
  survey::GameBindings bindings[kPassKinds];
  std::vector<FakeView> views[kPassKinds];
  FakeExpected expected[kPassKinds];
  std::vector<FakeTexture> textures[kPassKinds];
  bool has[kPassKinds] = {};                          // the kind's data was there
  std::map<std::string, std::vector<uint8_t>> bytes;  // per buffer file

  // `skip` leaves one view's descriptor uninitialized (kind, resource, element), for the poison check.
  bool Build(Gpu& gpu, const std::filesystem::path& root, std::string* error, int skip_kind = -1,
             uint32_t skip_resource = 0, uint32_t skip_element = 0) {
    D3D12_DESCRIPTOR_HEAP_DESC desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 8192,
                                       D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)))) return false;
    const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    uint32_t next = 0;
    for (const FakeKind& k : kFakeKinds) {
      const int ki = static_cast<int>(k.kind);
      if (k.optional && !std::filesystem::exists(root / k.name / "manifest.txt")) continue;
      if (!Load(root / k.name, &views[ki], &expected[ki], &textures[ki])) {
        *error = std::string("no data for ") + k.name;
        return false;
      }
      has[ki] = true;
      size_t count = 0;
      const PassResource* resources = PassResources(k.kind, &count);
      survey::GameBindings& game = bindings[ki];
      game.kind = k.kind;
      if (k.kind == PassKind::kBase || k.kind == PassKind::kShadowMesh) game.uv_sets = 1;  // single-set fixtures
      uint32_t texture_slots = survey::kElements;
      for (const FakeTexture& t : textures[ki]) texture_slots = std::max(texture_slots, t.slot + 1);
      std::vector<uint32_t>& start = starts_[ki];
      start.resize(count);
      for (size_t r = 0; r < count; ++r) {
        start[r] = next;
        next += !resources[r].array ? 1 : resources[r].pixel ? texture_slots : survey::kElements;
        game.tables[r] = {heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64{start[r]} * increment};
      }
      // The textures: the pixel shader's texture table (the masks, or the base colours and metallic).
      size_t texture_table = count;
      for (size_t r = 0; r < count; ++r)
        if (resources[r].pixel && resources[r].dimension == 4) texture_table = r;
      for (const FakeTexture& t : textures[ki]) {
        ID3D12Resource* texture = texture_table < count ? GameTexture(gpu, t.dir, t.id) : nullptr;
        if (texture == nullptr) {
          *error = "texture " + std::to_string(t.id) + " not made";
          return false;
        }
        keep_.push_back(texture);
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += size_t{start[texture_table] + t.slot} * increment;
        gpu.device->CreateShaderResourceView(texture, nullptr, cpu);
      }
      for (const FakeView& v : views[ki]) {
        if (buffers_.count(v.path) == 0) {
          bytes[v.path] = ReadCaptureBuffer(v.path);
          buffers_[v.path] = gpu.Upload(bytes[v.path]);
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
        srv.Buffer.StructureByteStride = srv.Format == DXGI_FORMAT_UNKNOWN ? FakeElementSize(v.type) : 0;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += size_t{start[v.resource] + v.element} * increment;
        if (!(ki == skip_kind && v.resource == skip_resource && v.element == skip_element))
          gpu.device->CreateShaderResourceView(buffers_[v.path], &srv, cpu);
      }
      globals_bytes_[ki] = ReadCaptureBuffer(root / k.name / "globals.bin");
      ID3D12Resource* globals = gpu.Upload(globals_bytes_[ki]);
      keep_.push_back(globals);
      game.globals = globals->GetGPUVirtualAddress();
      if (k.kind == PassKind::kBase || k.kind == PassKind::kMasked || k.kind == PassKind::kAlbedo ||
          k.kind == PassKind::kShadowMesh || k.kind == PassKind::kCulling) {
        ID3D12Resource* groups = gpu.Upload(ReadCaptureBuffer(root / k.name / "groups.bin"));
        keep_.push_back(groups);
        game.groups = groups->GetGPUVirtualAddress();
      }
      if (k.kind == PassKind::kMasked || k.kind == PassKind::kAlbedo) {
        ID3D12Resource* pixel = gpu.Upload(ReadCaptureBuffer(root / k.name / "pixel_globals.bin"));
        keep_.push_back(pixel);
        game.pixel_globals = pixel->GetGPUVirtualAddress();
      }
    }
    arena = {heap, increment, next, desc.NumDescriptors};
    return true;
  }

  // The culling chain and the base pass as they are for groups the game holds and does not draw: nothing in their work
  // lists, and the count of the groups in their batches (GameBindings::held). A slot below it that the dump has no
  // group for is a null view, which reads as empty.
  bool HoldAll(Gpu& gpu) {
    ID3D12Resource* none = gpu.Upload(std::vector<uint32_t>(4096));
    keep_.push_back(none);
    for (const PassKind kind : {PassKind::kCulling, PassKind::kLod, PassKind::kMeshlet, PassKind::kBase}) {
      const int ki = static_cast<int>(kind);
      if (!has[ki]) continue;
      if (expected[ki].elements.empty()) return false;
      size_t count = 0;
      const PassResource* resources = PassResources(kind, &count);
      const uint32_t held = expected[ki].elements.rbegin()->first + 1;
      std::set<std::pair<uint32_t, uint32_t>> there;
      for (const FakeView& v : views[ki]) there.insert({v.resource, v.element});
      for (uint32_t r = 0; r < count; ++r) {
        const PassResource& resource = resources[r];
        const std::string name = resource.name;
        const bool counts = name.find("InstanceCount") != std::string::npos || name.rfind("Num", 0) == 0;
        if (!resource.array && !counts) continue;
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Format = resource.stride != 0                            ? DXGI_FORMAT_UNKNOWN
                     : resource.return_type == D3D_RETURN_TYPE_FLOAT ? DXGI_FORMAT_R32_FLOAT
                                                                     : DXGI_FORMAT_R32_UINT;
        srv.Buffer.NumElements = 4096;
        srv.Buffer.StructureByteStride = resource.stride;
        for (uint32_t e = 0; e < (counts ? 1u : held); ++e) {
          if (!counts && there.count({r, e}) != 0) continue;
          D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
          cpu.ptr += size_t{starts_[ki][r] + e} * arena.increment;
          gpu.device->CreateShaderResourceView(counts ? none : nullptr, &srv, cpu);
        }
      }
      bindings[ki].held = held;
    }
    return true;
  }

  // A word of a pass's $Globals (0 when the pass has none, or past its end).
  uint32_t GlobalsWord(PassKind kind, uint32_t offset) const {
    const std::vector<uint8_t>& g = globals_bytes_[static_cast<int>(kind)];
    uint32_t value = 0;
    if (offset + 4 <= g.size()) memcpy(&value, g.data() + offset, 4);
    return value;
  }
  // That word changed for the frames after (a new upload, bound in the pass's place; the old one kept): build 50's
  // keep_test gives a chain's meshlet pass another chain's global slots (BatchableCountsParameters.y, +420), as the
  // game gives its slots to the groups in view.
  bool SetGlobalsWord(Gpu& gpu, PassKind kind, uint32_t offset, uint32_t value) {
    const int ki = static_cast<int>(kind);
    std::vector<uint8_t>& g = globals_bytes_[ki];
    if (!has[ki] || offset + 4 > g.size()) return false;
    memcpy(g.data() + offset, &value, 4);
    ID3D12Resource* globals = gpu.Upload(g);
    keep_.push_back(globals);
    bindings[ki].globals = globals->GetGPUVirtualAddress();
    return true;
  }

  // A second dispatch of `kind` (the masked prepass's or the albedo capture's), as the game draws a group's meshes in
  // several dispatches, each with batches of its own: every batch split in two, its first `first_share` of entries
  // left to bindings[kind] and the rest given to split[kind] (has_split). `offset_stride`: the offsets a batch keeps
  // (the prepass four, the base pass one). Resources 1 and 2 are the batches' offsets and counts (PassResources'
  // order).
  survey::GameBindings split[kPassKinds];
  bool has_split[kPassKinds] = {};
  bool SplitBatches(Gpu& gpu, PassKind kind, uint32_t offset_stride, double first_share = 0.5) {
    const int ki = static_cast<int>(kind);
    const FakeView* offsets = View(kind, 1, 0);
    const FakeView* counts = View(kind, 2, 0);
    if (!has[ki] || offsets == nullptr || counts == nullptr || offsets->type != "u32" || counts->type != "u32")
      return false;
    std::vector<uint32_t> first_offsets(offsets->count), first_counts(counts->count);
    memcpy(first_offsets.data(), ViewBytes(*offsets), first_offsets.size() * 4);
    memcpy(first_counts.data(), ViewBytes(*counts), first_counts.size() * 4);
    std::vector<uint32_t> rest_offsets = first_offsets, rest_counts = first_counts;
    for (size_t b = 0; b < first_counts.size(); ++b) {
      const uint32_t half = static_cast<uint32_t>(first_counts[b] * first_share);
      rest_counts[b] = first_counts[b] - half;
      first_counts[b] = half;
      if (b * offset_stride < rest_offsets.size()) rest_offsets[b * offset_stride] += half;
    }
    uint32_t at = 0;
    if (!arena.Take(4, &at)) return false;
    const auto view_of = [&](const std::vector<uint32_t>& words, uint32_t slot) {
      ID3D12Resource* buffer = gpu.Upload(words);
      keep_.push_back(buffer);
      D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
      srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Format = DXGI_FORMAT_R32_UINT;
      srv.Buffer.NumElements = static_cast<UINT>(words.size());
      gpu.device->CreateShaderResourceView(buffer, &srv, arena.Cpu(slot));
      return arena.Gpu(slot);
    };
    split[ki] = bindings[ki];
    bindings[ki].tables[1] = view_of(first_offsets, at);
    bindings[ki].tables[2] = view_of(first_counts, at + 1);
    split[ki].tables[1] = view_of(rest_offsets, at + 2);
    split[ki].tables[2] = view_of(rest_counts, at + 3);
    has_split[ki] = true;
    return true;
  }

  // A single view's bytes in a default-heap buffer of its own, bound in the view's place: one a test's list can write
  // over between its dispatches, as the game's compute passes fill a batch's work list and counts (the views' own
  // buffers are upload buffers, written only between frames). COMMON between lists, as the game's are.
  ID3D12Resource* MakeWritable(Gpu& gpu, PassKind kind, uint32_t resource) {
    const int ki = static_cast<int>(kind);
    const FakeView* v = View(kind, resource, 0);
    uint32_t at = 0;
    if (!has[ki] || v == nullptr || (v->type != "u32" && v->type != "u32x2") || !arena.Take(1, &at)) return nullptr;
    const uint32_t size = FakeElementSize(v->type);
    ID3D12Resource* buffer = gpu.Default(ViewBytes(*v), size_t{v->count} * size);
    keep_.push_back(buffer);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Format = size == 8 ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R32_UINT;
    srv.Buffer.NumElements = v->count;
    gpu.device->CreateShaderResourceView(buffer, &srv, arena.Cpu(at));
    bindings[ki].tables[resource] = arena.Gpu(at);
    return buffer;
  }

  // A view by kind, resource and element, or null.
  const FakeView* View(PassKind kind, uint32_t resource, uint32_t element) const {
    for (const FakeView& v : views[static_cast<int>(kind)])
      if (v.resource == resource && v.element == element) return &v;
    return nullptr;
  }
  // The bytes a view covers.
  const uint8_t* ViewBytes(const FakeView& v) const {
    return bytes.at(v.path).data() + size_t{v.first} * FakeElementSize(v.type);
  }

  // Changes the dwords of a view of 4-byte elements in place, in its buffer and in `bytes`, as streaming changes the
  // game's arrays (call it between frames, with the GPU idle).
  bool WriteWords(PassKind kind, uint32_t resource, uint32_t element, const std::vector<uint32_t>& words) {
    const FakeView* v = View(kind, resource, element);
    if (v == nullptr || FakeElementSize(v->type) != 4 || words.size() > v->count) return false;
    const size_t at = size_t{v->first} * 4;
    memcpy(bytes[v->path].data() + at, words.data(), words.size() * 4);
    uint8_t* mapped = nullptr;
    if (FAILED(buffers_[v->path]->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
    memcpy(mapped + at, words.data(), words.size() * 4);
    buffers_[v->path]->Unmap(0, nullptr);
    return true;
  }

  ~FakeGame() {
    for (auto& [path, buffer] : buffers_) buffer->Release();
    for (ID3D12Resource* r : keep_) r->Release();
    if (heap != nullptr) heap->Release();
  }

 private:
  static bool Load(const std::filesystem::path& folder, std::vector<FakeView>* views, FakeExpected* expected,
                   std::vector<FakeTexture>* textures) {
    std::ifstream manifest(folder / "manifest.txt");
    std::string row;
    while (std::getline(manifest, row)) {
      std::istringstream in(row);
      if (row.rfind("texture", 0) == 0) {
        std::string word;
        FakeTexture t;
        if (in >> word >> t.slot >> t.dir >> t.id) textures->push_back(t);
        continue;
      }
      FakeView v;
      if (in >> v.resource >> v.element >> v.path >> v.type >> v.first >> v.count) views->push_back(v);
    }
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
        FakeExpectedElement& x = expected->elements[e];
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

  std::map<std::string, ID3D12Resource*> buffers_;
  std::vector<ID3D12Resource*> keep_;
  std::vector<uint32_t> starts_[kPassKinds];        // per resource of the kind, its table's first descriptor
  std::vector<uint8_t> globals_bytes_[kPassKinds];  // per pass kind its $Globals as uploaded last
};

}  // namespace ff7rt::test
