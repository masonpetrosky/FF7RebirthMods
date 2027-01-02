// Offline test of the masks (src/capture/game_survey.hlsl "Masks", src/capture/survey.cpp) on the Kalm frame's masked
// prepass dispatch 4564 (tools/export_masks_reference.py from tools/rdc_meshdispatch.py's dump and
// tools/rdc_textures.py's masks): its views laid out as the game's tables, MaterialTextures holding only the slots the
// frame read (the others left uninitialized: GPU-based validation reports a read of any of them), its constant buffers
// as root constant buffers. masks_test <reference folder> [--gbv] [--dump folder]
//   Round 1 (a request for the dispatch's group): the claims must be exactly the (element, material) pairs its batch
//   draws; each claim's mask, at the first mip no larger than 512 and one bit a texel at least 0.5, compared to the
//   Python reference and to a CPU decoder qualified by a separate GPU probe (see docs/lighting-tests.md); each
//   record masked, opaque or transparent as the bits say, in the list and in the group's table.
//   Round 2: nothing left to claim. A request for a group the dispatch does not reference: not found, no claim.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "capture/native_leaf.hpp"
#include "capture/survey.hpp"
#include "gpu.hpp"
#include "kBc4Probe.h"
#include "textures.hpp"

namespace {

using ff7rt::PassKind;
using ff7rt::test::Bc4Decoder;
using ff7rt::test::Bc4Texel;
using ff7rt::test::Gpu;

// Qualify a single CPU model before looking at any captured masks. The vendor ID alone is insufficient.
bool ProbeBc4(Gpu& gpu, bool& matches_nvidia, bool& matches_spec) {
  using namespace ff7rt::compute;
  using Microsoft::WRL::ComPtr;
  constexpr uint32_t kPairs = 256 * 256;
  std::vector<uint8_t> blocks(kPairs * 8);
  for (uint32_t pair = 0; pair < kPairs; ++pair) {
    blocks[pair * 8] = static_cast<uint8_t>(pair);
    blocks[pair * 8 + 1] = static_cast<uint8_t>(pair >> 8);
    for (uint32_t code = 0; code < 8; ++code) {
      const uint32_t bits = code << (3 * code);
      for (uint32_t i = 0; i < 3; ++i) blocks[pair * 8 + 2 + i] |= static_cast<uint8_t>(bits >> (8 * i));
    }
  }
  ComPtr<ID3D12Resource> texture, output;
  texture.Attach(ff7rt::test::Bc4Texture(gpu, blocks, 1024, 1024));
  output.Attach(gpu.Uav(kPairs * 8 * sizeof(float), 0xff));  // NaNs expose any unwritten probe results.
  ComPtr<ID3D12DescriptorHeap> heap;
  D3D12_DESCRIPTOR_HEAP_DESC desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  if (!texture || !output || FAILED(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)))) return false;
  gpu.device->CreateShaderResourceView(texture.Get(), nullptr, heap->GetCPUDescriptorHandleForHeapStart());
  D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1};
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pso;
  std::string error;
  root.Attach(MakeRootSignature(gpu.device, {RootTable(&range), RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0)},
                                "BC4 probe", &error));
  if (root) pso.Attach(MakePipeline(gpu.device, root.Get(), kBc4Probe, sizeof(kBc4Probe), "BC4 probe", &error));
  if (!pso) {
    std::printf("BC4 probe: %s\n", error.c_str());
    return false;
  }
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetDescriptorHeaps(1, heap.GetAddressOf());
    list->SetComputeRootSignature(root.Get());
    list->SetPipelineState(pso.Get());
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
    list->Dispatch(32, 32, 8);
  });
  const auto red = gpu.ReadArray<float>(output.Get(), kPairs * 8);
  uint32_t spec = 0, nvidia = 0;
  for (uint32_t i = 0; i < kPairs * 8; ++i) {
    const uint32_t x = 4 * ((i / 8) % 256) + i % 4, y = 4 * (i / 2048) + (i / 4) % 2;
    if (!(red[i] >= 0 && red[i] <= 1)) return false;
    const bool keep = red[i] >= 0.5f;
    const bool expected = Bc4Texel(blocks, 1024, x, y) >= 0.5f;
    if (i % 8 < 2 && keep != expected) return false;  // Selectors 0 and 1 read the endpoints directly.
    spec += keep != expected;
    nvidia += keep != (Bc4Texel(blocks, 1024, x, y, Bc4Decoder::kNvidia) >= 0.5f);
  }
  std::printf("BC4 probe: %u decisions at 0.5, differences from specification %u, NVIDIA model %u\n", kPairs * 8, spec,
              nvidia);
  matches_nvidia = nvidia == 0;
  matches_spec = spec == 0;
  return true;
}

struct View {
  uint32_t resource = 0, element = 0, first = 0, count = 0;
  std::string path, type;
};

uint32_t ElementSize(const std::string& type) {
  if (type == "u32" || type == "f32") return 4;
  if (type == "u32x2") return 8;
  return static_cast<uint32_t>(std::stoul(type.substr(1)));
}

}  // namespace

int main(int argc, char** argv) {
  bool gbv = false;
  const char* dump = nullptr;
  for (int i = 2; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    else if (std::string(argv[i]) == "--dump" && i + 1 < argc) dump = argv[++i];
    else return 2;
  }
  if (argc < 2) {
    std::printf("usage: masks_test <reference folder> [--gbv] [--dump folder]\n");
    return 2;
  }
  const std::filesystem::path root = argv[1];
  Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::printf("no device\n");
    return 2;
  }
  std::string error;
  if (!ff7rt::survey::Initialize(gpu.device, &error)) {
    std::printf("survey: %s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Checks check;
  bool nvidia = false, spec = false;
  if (!ProbeBc4(gpu, nvidia, spec)) {
    std::printf("BC4 device probe failed\n");
    return 2;
  }

  // The reference.
  std::vector<View> views;
  std::map<uint32_t, uint32_t> textures;  // slot -> resource id
  std::filesystem::path masks_dir;
  {
    std::ifstream manifest(root / "manifest.txt");
    std::string line;
    while (std::getline(manifest, line)) {
      std::istringstream in(line);
      if (line.rfind("texture", 0) == 0) {
        std::string word, dir;
        uint32_t slot, rid;
        in >> word >> slot >> dir >> rid;
        textures[slot] = rid;
        masks_dir = dir;
        continue;
      }
      View v;
      if (in >> v.resource >> v.element >> v.path >> v.type >> v.first >> v.count) views.push_back(v);
    }
  }
  struct Group {
    uint64_t fingerprint = 0;
    std::set<std::pair<uint32_t, uint32_t>> claims;  // (element, material)
    std::map<uint32_t, uint32_t> slots;              // material -> slot within this group
  };
  std::map<uint32_t, Group> groups;
  struct Mask {
    uint32_t width = 0, height = 0, mip = 0;
  };
  std::map<uint32_t, Mask> masks;  // by slot
  {
    std::ifstream expected(root / "expected.txt");
    std::string line, word, hex;
    while (std::getline(expected, line)) {
      std::istringstream in(line);
      in >> word;
      if (word == "element") {
        uint32_t e;
        in >> e >> word >> hex;
        groups[e].fingerprint = std::stoull(hex, nullptr, 16);
      } else if (word == "claim") {
        uint32_t e, m, slot;
        in >> e >> m >> slot;
        groups[e].claims.insert({e, m});
        groups[e].slots[m] = slot;
      } else if (word == "mask") {
        uint32_t slot;
        Mask k;
        in >> slot >> k.width >> k.height >> k.mip;
        masks[slot] = k;
      }
    }
  }
  check(!views.empty() && !groups.empty(), "no reference data");
  for (const auto& [element, group] : groups) {
    if (!group.fingerprint || group.claims.empty() || group.claims.size() > ff7rt::survey::kMaskClaims ||
        element >= 64) {
      std::printf("Need a complete group reference with 1 to %u materials at element %u\n", ff7rt::survey::kMaskClaims,
                  element);
      return 2;
    }
    for (const auto& [material, slot] : group.slots) {
      if (!masks.count(slot) || !textures.count(slot)) {
        std::printf("Missing mask for material %u at element %u (slot %u)\n", material, element, slot);
        return 2;
      }
    }
  }

  // The game's tables: one per resource of the masked prepass (game_passes.cpp), arrays 64 descriptors (the masks as
  // many as the largest slot needs).
  size_t resource_count = 0;
  const ff7rt::PassResource* resources = ff7rt::PassResources(PassKind::kMasked, &resource_count);
  uint32_t mask_table = 64;
  for (const auto& [slot, rid] : textures) mask_table = std::max(mask_table, slot + 1);
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64 * 8 + mask_table,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  ff7rt::survey::GameBindings game;
  game.kind = PassKind::kMasked;
  std::vector<uint32_t> start(resource_count);
  uint32_t next = 0;
  for (size_t r = 0; r < resource_count; ++r) {
    start[r] = next;
    next += !resources[r].array ? 1 : resources[r].pixel ? mask_table : 64;
    game.tables[r] = {heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64{start[r]} * increment};
  }
  std::map<std::string, ID3D12Resource*> buffers;
  std::vector<ID3D12Resource*> keep;
  for (const View& v : views) {
    if (buffers.count(v.path) == 0) buffers[v.path] = gpu.Upload(ff7rt::test::ReadCaptureBuffer(v.path));
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Format = v.type == "u32"     ? DXGI_FORMAT_R32_UINT
                 : v.type == "u32x2" ? DXGI_FORMAT_R32G32_UINT
                                     : DXGI_FORMAT_UNKNOWN;
    srv.Buffer.FirstElement = v.first;
    srv.Buffer.NumElements = v.count;
    srv.Buffer.StructureByteStride = srv.Format == DXGI_FORMAT_UNKNOWN ? ElementSize(v.type) : 0;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += size_t{start[v.resource] + v.element} * increment;
    gpu.device->CreateShaderResourceView(buffers[v.path], &srv, cpu);
  }
  const uint32_t texture_table = start[resource_count - 1];
  std::map<uint32_t, ID3D12Resource*> sources;
  for (const auto& [slot, rid] : textures) {
    ID3D12Resource* t = ff7rt::test::GameTexture(gpu, masks_dir, rid);
    check(t != nullptr, "mask texture " + std::to_string(rid) + " not made");
    if (t == nullptr) return 2;
    keep.push_back(t);
    sources.emplace(slot, t);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += size_t{texture_table + slot} * increment;
    gpu.device->CreateShaderResourceView(t, nullptr, cpu);
  }
  for (const auto& [name, address] : {std::pair{"globals.bin", &game.globals}, std::pair{"groups.bin", &game.groups},
                                      std::pair{"pixel_globals.bin", &game.pixel_globals}}) {
    ID3D12Resource* cb = gpu.Upload(ff7rt::test::ReadCaptureBuffer(root / name));
    keep.push_back(cb);
    *address = cb->GetGPUVirtualAddress();
  }

  // Simulate texture streaming by changing the same game's descriptor between completed lists.
  const auto set_levels = [&](uint32_t limit) {
    std::map<uint32_t, uint32_t> sizes;
    for (const auto& [slot, source] : sources) {
      const auto desc = source->GetDesc();
      auto w = static_cast<uint32_t>(desc.Width), h = desc.Height;
      uint32_t mip = 0;
      while (mip + 1 < desc.MipLevels && std::max(w, h) > limit) {
        w = std::max(1u, w >> 1);
        h = std::max(1u, h >> 1);
        ++mip;
      }
      D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
      srv.Format = desc.Format;
      srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Texture2D.MostDetailedMip = mip;
      srv.Texture2D.MipLevels = desc.MipLevels - mip;
      auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
      cpu.ptr += size_t{texture_table + slot} * increment;
      gpu.device->CreateShaderResourceView(source, &srv, cpu);
      sizes[slot] = std::min(512u, w) | (std::min(512u, h) << 16);
    }
    return sizes;
  };

  // Ours: the survey record, the arena (status words, the group's table, the rounds' lists), the pool, the requests.
  constexpr uint32_t kArenaBytes = 1u << 20, kTable = 4096, kLists = kTable + 4 * ff7rt::survey::kMaskTableWords;
  constexpr uint32_t kPoolSlots = 2 * ff7rt::survey::kMaskClaims;
  // Material numbers and mask tables are local to each group. Exercise each
  // request against the unmodified dispatch, with an empty table on entry.
  for (const auto& [wanted, group] : groups) {
    const uint64_t fingerprint = group.fingerprint;
    const auto& want_claims = group.claims;
    const auto& slot_of = group.slots;
    std::printf("element %u, fingerprint %016llx\n", wanted, static_cast<unsigned long long>(fingerprint));
    ID3D12Resource* survey = gpu.Uav(ff7rt::survey::kRecordStride);
    ID3D12Resource* arena = gpu.Uav(kArenaBytes);
    const size_t leaf_start = size_t{kPoolSlots} * ff7rt::survey::kMaskSlotBytes + ff7rt::leaf::kPatterns;
    // Only the new tag and claim area needs clearing. Keep poison in the old masks and past the end.
    std::vector<uint8_t> initial(leaf_start + ff7rt::leaf::kExtra + 16, 0xa5);
    std::fill_n(initial.begin() + leaf_start, ff7rt::leaf::kHead, uint8_t{0});
    ID3D12Resource* pool = gpu.Default(initial.data(), initial.size(), 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const auto round = [&](uint64_t fp, uint32_t ticket, uint32_t list, uint32_t first_slot,
                           uint32_t capacity = ff7rt::survey::kMaskClaims) {
      ff7rt::survey::MaskRequest q;
      q.fingerprint = fp;
      q.status_word = 4 * ticket;  // a word each
      q.ticket = ticket;
      q.table = kTable;
      q.list = list;
      q.first_slot = first_slot;
      q.slots = kPoolSlots;
      q.foliage = true;
      q.capacity = capacity;
      std::vector<uint8_t> bytes(ff7rt::survey::kRequestBytes);
      ff7rt::survey::WriteMaskRequest(bytes.data(), q);
      ID3D12Resource* requests = gpu.Upload(bytes);
      gpu.Run([&](ID3D12GraphicsCommandList* l) {
        l->SetDescriptorHeaps(1, &heap);
        ff7rt::survey::Outputs out;
        out.survey = survey->GetGPUVirtualAddress();
        out.arena = arena->GetGPUVirtualAddress();
        out.arena_bytes = kArenaBytes;
        out.requests = requests->GetGPUVirtualAddress();
        out.request_count = 1;
        out.masks = pool->GetGPUVirtualAddress();
        ff7rt::survey::Record(l, game, out);
      });
      requests->Release();
      ff7rt::survey::SurveyRecord record;
      check(ff7rt::survey::Parse(gpu.Read(survey, ff7rt::survey::kRecordBytes).data(), 1, &record) &&
                record.kind == PassKind::kMasked,
            "no masked prepass record");
      return record;
    };

    // Round 1.
    const ff7rt::survey::SurveyRecord first = round(fingerprint, 1, kLists, 0);
    check(first.elements[wanted].referenced && first.elements[wanted].fingerprint == fingerprint,
          "element not found with its fingerprint");
    check(first.request_element[0] == wanted && first.request_status[0] == 1,
          "round 1: the request was not found here");
    const std::vector<uint8_t> bytes = gpu.Read(arena, kArenaBytes);
    const auto word = [&](uint32_t at) {
      uint32_t v;
      memcpy(&v, bytes.data() + at, 4);
      return v;
    };
    const uint32_t count = std::min(word(kLists), ff7rt::survey::kMaskClaims);
    std::set<std::pair<uint32_t, uint32_t>> got_claims;
    const std::vector<uint8_t> pool_bytes = gpu.Read(pool, size_t{kPoolSlots} * ff7rt::survey::kMaskSlotBytes);
    uint32_t masked = 0, opaque = 0, transparent = 0;
    uint64_t texels = 0, differ = 0, differ_far = 0, differ_model = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t element = word(kLists + 16 + 8 * i), material = word(kLists + 20 + 8 * i);
      const uint32_t record = word(kLists + 16 + 8 * ff7rt::survey::kMaskClaims + 4 * i);
      got_claims.insert({element, material});
      check(word(kTable + 4 * material) == record,
            "material " + std::to_string(material) + ": the table's record differs");
      const uint32_t slot = slot_of.count(material) ? slot_of.at(material) : ~0u;
      const auto mk = masks.find(slot);
      if (mk == masks.end()) continue;
      const std::vector<uint32_t> want =
          ff7rt::test::ReadArray<uint32_t>(root / ("mask_" + std::to_string(slot) + ".bin"));
      const std::vector<uint32_t> close_to =
          ff7rt::test::ReadArray<uint32_t>(root / ("near_" + std::to_string(slot) + ".bin"));
      const uint32_t n = mk->second.width * mk->second.height;
      const auto desc = sources.at(slot)->GetDesc();
      const auto mip = mk->second.mip;
      if (desc.Format != DXGI_FORMAT_BC4_UNORM || mip >= desc.MipLevels) return 2;
      const uint32_t pitch = std::max(1u, static_cast<uint32_t>(desc.Width) >> mip);
      const uint32_t height = std::max(1u, desc.Height >> mip);
      const auto blocks = ff7rt::test::ReadFile(
          masks_dir / ("tex" + std::to_string(textures.at(slot)) + "_mip" + std::to_string(mip) + ".bin"));
      if (!n || mk->second.width != std::min(512u, pitch) || mk->second.height != std::min(512u, height) ||
          blocks.size() != size_t{(pitch + 3) / 4} * ((height + 3) / 4) * 8 || want.size() != (n + 31) / 32 ||
          close_to.size() != want.size()) {
        std::printf("bad reference for mask slot %u\n", slot);
        return 2;
      }
      uint32_t wrong_ref = 0;
      bool all = true, any = false;
      const uint8_t* bits = pool_bytes.data() + size_t{i} * ff7rt::survey::kMaskSlotBytes;  // first slot 0
      if (nvidia && pitch == 512 &&
          (textures.at(slot) == 381852 || textures.at(slot) == 938704 || textures.at(slot) == 173898 ||
           textures.at(slot) == 693236)) {
        const size_t head = size_t{kPoolSlots} * ff7rt::survey::kMaskSlotBytes + ff7rt::leaf::kPatterns;
        const auto mark = gpu.Read(pool, 4, head + i * 4);
        uint32_t tag = 0;
        std::memcpy(&tag, mark.data(), 4);
        check(tag == (FF7RT_BLADE_TAG | 9u), "wrong live mask tag");
        ff7rt::leaf::Storage owned;
        check(owned.Open(gpu.device), "native cache initialization");
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ff7rt::compute::Transition(list, pool, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
          owned.Publish(list, pool, head, 0x03ff0000u);
        });
        uint32_t wrong = 0, checked = 0;
        for (uint32_t level = 0; level < 10; ++level) {
          const auto src = ff7rt::test::ReadFile(
              masks_dir / ("tex" + std::to_string(textures.at(slot)) + "_mip" + std::to_string(level) + ".bin"));
          const auto copied = ff7rt::test::ReadTexture(gpu, owned.texture[1].Get(), ff7rt::leaf::kRead, 1, level);
          const uint32_t width = 512u >> level;
          const uint32_t across = (width + 3u) / 4u;
          if (src.size() != size_t{across} * across * 8 || copied.size() != size_t{width} * width) return 2;
          for (uint32_t y = 0; y < width; ++y)
            for (uint32_t x = 0; x < width; ++x) {
              const float red = Bc4Texel(src, width, x, y, Bc4Decoder::kNvidia);
              wrong += copied[y * width + x] != uint8_t(red * 255.f + .5f);
            }
          checked += width * width;
        }
        std::printf("Native R8 slot %u all 10 mips, %u of %u texels differ\n", slot, wrong, checked);
        check(wrong == 0, "R8 copy mismatch");
        const auto guard = gpu.Read(pool, 16, head + ff7rt::leaf::kExtra);
        check(std::all_of(guard.begin(), guard.end(), [](uint8_t b) { return b == 0xa5; }),
              "past end of leaf extension");
      }
      if (dump != nullptr) {
        std::ofstream out(std::filesystem::path(dump) / ("got_" + std::to_string(slot) + ".bin"), std::ios::binary);
        out.write(reinterpret_cast<const char*>(bits), (n + 7) / 8);
        out.close();
        check(out.good(), "cannot dump slot " + std::to_string(slot));
      }
      for (uint32_t t = 0; t < n; ++t) {
        uint32_t w;
        memcpy(&w, bits + (t / 32) * 4, 4);
        const bool g = (w >> (t % 32) & 1) != 0, e = (want[t / 32] >> (t % 32) & 1) != 0;
        const bool close = (close_to[t / 32] >> (t % 32) & 1) != 0;
        const uint32_t x = t % mk->second.width, y = t / mk->second.width;
        wrong_ref += e != (Bc4Texel(blocks, pitch, x, y) >= 0.5f);
        if (nvidia) differ_model += g != (Bc4Texel(blocks, pitch, x, y, Bc4Decoder::kNvidia) >= 0.5f);
        all = all && g;
        any = any || g;
        ++texels;
        differ += g != e;
        differ_far += g != e && !close;
      }
      check(!wrong_ref, "Python reference disagrees with BC4 source at slot " + std::to_string(slot));
      const uint32_t expect =
          all    ? ff7rt::survey::kMaskOpaque
          : !any ? ff7rt::survey::kMaskTransparent
                 : ff7rt::survey::kMaskMasked | (mk->second.height - 1) << 21 | (mk->second.width - 1) << 12 | i;
      check(record == expect, "material " + std::to_string(material) + ": record " + std::to_string(record) + ", not " +
                                  std::to_string(expect));
      masked += (record & 0xC0000000u) == ff7rt::survey::kMaskMasked;
      opaque += record == ff7rt::survey::kMaskOpaque;
      transparent += record == ff7rt::survey::kMaskTransparent;
    }
    check(got_claims == want_claims, "round 1 claimed " + std::to_string(got_claims.size()) + " materials, not the " +
                                         std::to_string(want_claims.size()) + " the batch draws");
    check(differ_far == 0, std::to_string(differ_far) + " mask texels differ away from the threshold");
    if (nvidia || spec) {
      const uint64_t wrong = nvidia ? differ_model : differ;
      std::printf("device model: %llu of %llu bits differ\n", static_cast<unsigned long long>(wrong),
                  static_cast<unsigned long long>(texels));
      check(!wrong, "mask differs from qualified CPU decode");
    } else {
      std::printf("unknown BC4 interpolation, checking 0.5%% bound\n");
      check(differ * 200 <= texels, std::to_string(differ) + " of " + std::to_string(texels) + " mask texels differ");
    }
    std::printf(
        "round 1: %u claims (the batch draws %zu materials), %u masked, %u opaque, %u transparent; %llu of %llu "
        "texels differ from the Python decode, %llu outside six steps of 0.5\n",
        count, want_claims.size(), masked, opaque, transparent, static_cast<unsigned long long>(differ),
        static_cast<unsigned long long>(texels), static_cast<unsigned long long>(differ_far));

    // Round 2: nothing left; a group the dispatch does not reference: not found.
    constexpr uint32_t kList2 = kLists + ff7rt::survey::kMaskListBytes + 256,
                       kList3 = kList2 + ff7rt::survey::kMaskListBytes + 256;
    const ff7rt::survey::SurveyRecord second = round(fingerprint, 2, kList2, ff7rt::survey::kMaskClaims);
    const uint32_t count2 = gpu.ReadArray<uint32_t>(arena, kList2 / 4 + 1)[kList2 / 4];
    check(second.request_status[0] == 1 && count2 == 0, "round 2 claimed " + std::to_string(count2));
    const ff7rt::survey::SurveyRecord third = round(fingerprint ^ 1, 3, kList3, ff7rt::survey::kMaskClaims);
    const uint32_t count3 = gpu.ReadArray<uint32_t>(arena, kList3 / 4 + 1)[kList3 / 4];
    check(third.request_status[0] == 0 && third.request_element[0] == ~0u && count3 == 0,
          "a group not referenced: status " + std::to_string(third.request_status[0]) + ", " + std::to_string(count3) +
              " claims");
    std::printf("round 2: %u claims; a group not referenced: status %u, %u claims\n", count2, third.request_status[0],
                count3);

    // Capture small levels first, refine them and stream out again. A sharper mask uses
    // another slot so a mesh record that still holds the smaller pitch keeps reading its own bits.
    arena->Release();
    arena = gpu.Uav(kArenaBytes);
    const auto coarse = set_levels(64);
    round(fingerprint, 4, kLists, 0);
    const auto before = gpu.ReadArray<uint32_t>(arena, kArenaBytes / 4);
    const auto before_masks = gpu.Read(pool, size_t{ff7rt::survey::kMaskClaims} * ff7rt::survey::kMaskSlotBytes);
    set_levels(~0u);
    round(fingerprint, 5, kList2, ff7rt::survey::kMaskClaims);
    const auto after = gpu.ReadArray<uint32_t>(arena, kArenaBytes / 4);
    const auto after_masks = gpu.Read(pool, size_t{kPoolSlots} * ff7rt::survey::kMaskSlotBytes);
    check(std::equal(before_masks.begin(), before_masks.end(), after_masks.begin()), "overwrote an earlier mip");
    std::set<uint32_t> sharper;
    uint32_t replaced = 0;
    for (const auto& [material, slot] : slot_of) {
      if (!coarse.count(slot)) continue;
      const Mask& m = masks.at(slot);
      const uint32_t index = kTable / 4 + material, stamp = index + ff7rt::survey::kMaskMaterials;
      const uint32_t target = m.width | (m.height << 16);
      check(before[stamp] == coarse.at(slot) && after[stamp] == target, "incorrect saved mask dimensions");
      if (coarse.at(slot) == target) {
        check(before[index] == after[index], "unchanged mask was copied again");
        continue;
      }
      sharper.insert(material);
      const uint32_t full = word(index * 4), updated = after[index];
      if ((full >> 30) == 3) {
        const uint32_t dst = updated & 4095u;
        check(dst >= ff7rt::survey::kMaskClaims && dst < kPoolSlots && (full >> 12) == (updated >> 12),
              "refined mask does not point at the new level");
        const size_t used = size_t{(m.width * m.height + 31) / 32} * 4;
        constexpr size_t stride = ff7rt::survey::kMaskSlotBytes;
        if (dst < kPoolSlots)
          check(!std::memcmp(pool_bytes.data() + (full & 4095u) * stride, after_masks.data() + dst * stride, used),
                "refinement differs from a direct full-resolution copy");
      } else {
        check(full == updated, "constant mask differs after refinement");
      }
    }
    const uint32_t refined = after[kList2 / 4];
    check(refined == sharper.size(), "incorrect number of mask upgrades");
    for (uint32_t i = 0; i < std::min(refined, ff7rt::survey::kMaskClaims); ++i) {
      const uint32_t m = after[kList2 / 4 + 5 + i * 2];
      const uint32_t old = after[kList2 / 4 + 4 + 3 * ff7rt::survey::kMaskClaims + i];
      check(sharper.erase(m) == 1 && old == before[kTable / 4 + m], "incorrect old mask in the retirement list");
      replaced += (old >> 30) == 3;
    }
    check(sharper.empty(), "a sharper mask was missed");
    set_levels(64);
    round(fingerprint, 6, kList3, 0);
    check(gpu.ReadArray<uint32_t>(arena, kList3 / 4 + 1)[kList3 / 4] == 0, "accepted coarser masks");
    set_levels(~0u);
    std::printf("streamed masks: %u refined, %u previous slots, no downgrades\n", refined, replaced);

    // No 64 consecutive free slots. Accept one claim at the last free
    // slot. Overflow must leave all other materials available for retry.
    arena->Release();
    arena = gpu.Uav(kArenaBytes);
    const size_t preceding = size_t{kPoolSlots - 1} * ff7rt::survey::kMaskSlotBytes;
    const auto protected_slots = gpu.Read(pool, preceding);
    for (uint32_t invalid : {0u, 2u, ff7rt::survey::kMaskClaims + 1}) {
      const uint32_t first_slot = invalid > 2 ? 0 : kPoolSlots - 1;
      const auto rejected = round(fingerprint, 7, kLists, first_slot, invalid);
      check(!rejected.request_status[0], "accepted an invalid capacity or a claim beyond the pool");
    }
    const auto single = round(fingerprint, 8, kLists, kPoolSlots - 1, 1);
    const auto limited = gpu.ReadArray<uint32_t>(arena, kArenaBytes / 4);
    check(single.request_status[0] == 1 && limited[kLists / 4 + 1] == 1, "did not use a one-slot gap");
    check(gpu.Read(pool, preceding) == protected_slots, "a short round touched earlier slots");
    const auto pending = [&](const std::vector<uint32_t>& words) {
      size_t missing = 0;
      for (const auto& [material, slot] : slot_of) {
        const uint32_t record = words[kTable / 4 + material];
        check(record != ff7rt::survey::kMaskClaimed, "material left claimed by an overflowing round");
        if (!record) ++missing;
      }
      return missing;
    };
    check(pending(limited) + 1 == slot_of.size(), "wrong number of claims in a short round");
    round(fingerprint, 9, kList2, 0);
    const auto completed = gpu.ReadArray<uint32_t>(arena, kArenaBytes / 4);
    check(pending(completed) == 0 && completed[kList2 / 4] + 1 == slot_of.size(),
          "overflowed materials were lost or recaptured");
    survey->Release();
    arena->Release();
    pool->Release();
  }
  for (auto& [path, b] : buffers) b->Release();
  for (ID3D12Resource* r : keep) r->Release();
  heap->Release();
  ff7rt::survey::Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
