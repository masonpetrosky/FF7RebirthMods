// Offline test of the masks (src/game_survey.hlsl "Masks", src/survey.cpp) on the Kalm frame's masked prepass dispatch
// 4564 (tools/export_masks_reference.py from tools/rdc_meshdispatch.py's dump and tools/rdc_textures.py's masks): its
// views laid out as the game's tables, MaterialTextures holding only the slots the frame read (the others left
// uninitialized: GPU-based validation reports a read of any of them), its constant buffers as root constant buffers.
// masks_test <reference folder> [--gbv]
//   Round 1 (a request for the dispatch's group): the claims must be exactly the (element, material) pairs its batch
//   draws; each claim's mask, at the first mip no larger than 512 and one bit a texel at least 0.5, equal to the BC4
//   data decoded in Python (texels within six steps of 0.5 may differ: the hardware's BC4 decoding differs from the
//   exact interpolation by up to 5/255, and 0.1% of Kalm's texels lie there; the game samples the same hardware); each
//   record masked, opaque or transparent as the bits say, in the list and in the group's table.
//   Round 2: nothing left to claim. A request for a group the dispatch does not reference: not found, no claim.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "survey.hpp"

namespace {

using ff7rt::PassKind;
using ff7rt::test::Gpu;

struct View {
  uint32_t resource = 0, element = 0, first = 0, count = 0;
  std::string path, type;
};

uint32_t ElementSize(const std::string& type) {
  if (type == "u32" || type == "f32") return 4;
  if (type == "u32x2") return 8;
  return static_cast<uint32_t>(std::stoul(type.substr(1)));
}

// A BC4 texture with every mip tools/rdc_textures.py saved (tightly packed rows of 8-byte blocks), ready to read.
ID3D12Resource* MaskTexture(Gpu& gpu, const std::filesystem::path& dir, uint32_t rid) {
  std::ifstream info_file(dir / ("tex" + std::to_string(rid) + ".json"));
  std::string text((std::istreambuf_iterator<char>(info_file)), std::istreambuf_iterator<char>());
  const auto number = [&](const char* key) {
    const size_t at = text.find(std::string("\"") + key + "\"");
    return at == std::string::npos ? 0u : static_cast<uint32_t>(std::stoul(text.substr(text.find(':', at) + 1)));
  };
  const uint32_t width = number("width"), height = number("height"), mips = number("mips");
  if (width == 0 || height == 0 || mips == 0) return nullptr;
  D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = static_cast<UINT16>(mips);
  desc.Format = DXGI_FORMAT_BC4_UNORM;
  desc.SampleDesc.Count = 1;
  ID3D12Resource* texture = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&texture))))
    return nullptr;
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(mips);
  std::vector<UINT> rows(mips);
  std::vector<UINT64> row_bytes(mips);
  UINT64 total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, mips, 0, footprints.data(), rows.data(), row_bytes.data(), &total);
  std::vector<uint8_t> staging(static_cast<size_t>(total), 0);
  for (uint32_t m = 0; m < mips; ++m) {
    const std::vector<uint8_t> data = ff7rt::test::ReadFile(dir / ("tex" + std::to_string(rid) + "_mip" +
                                                                   std::to_string(m) + ".bin"));
    const size_t packed = static_cast<size_t>(row_bytes[m]);
    for (UINT r = 0; r < rows[m] && (r + 1) * packed <= data.size(); ++r)
      memcpy(staging.data() + footprints[m].Offset + size_t{r} * footprints[m].Footprint.RowPitch,
             data.data() + r * packed, packed);
  }
  ID3D12Resource* upload = gpu.Upload(staging);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    for (uint32_t m = 0; m < mips; ++m) {
      D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
      dst.SubresourceIndex = m;
      D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
      src.PlacedFootprint = footprints[m];
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = texture;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &b);
  });
  upload->Release();
  return texture;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: masks_test <reference folder> [--gbv]\n");
    return 2;
  }
  const std::filesystem::path root = argv[1];
  const bool gbv = argc > 2 && std::string(argv[2]) == "--gbv";
  const char* dump = argc > 3 && std::string(argv[2]) == "--dump" ? argv[3] : nullptr;  // got_<slot>.bin there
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
  int wrong = 0;
  const auto check = [&](bool ok, const std::string& what) {
    if (!ok && ++wrong <= 40) std::printf("  FAIL: %s\n", what.c_str());
  };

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
  uint64_t fingerprint = 0;
  std::set<std::pair<uint32_t, uint32_t>> want_claims;  // (element, material)
  std::map<uint32_t, uint32_t> slot_of;                 // material -> slot
  struct Mask {
    uint32_t width = 0, height = 0;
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
        fingerprint = std::stoull(hex, nullptr, 16);
      } else if (word == "claim") {
        uint32_t e, m, slot;
        in >> e >> m >> slot;
        want_claims.insert({e, m});
        slot_of[m] = slot;
      } else if (word == "mask") {
        uint32_t slot;
        Mask k;
        in >> slot >> k.width >> k.height;
        masks[slot] = k;
      }
    }
  }
  check(!views.empty() && fingerprint != 0 && !want_claims.empty(), "no reference data");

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
    if (buffers.count(v.path) == 0) buffers[v.path] = gpu.Upload(ff7rt::test::ReadFile(v.path));
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Format = v.type == "u32" ? DXGI_FORMAT_R32_UINT : v.type == "u32x2" ? DXGI_FORMAT_R32G32_UINT
                                                                            : DXGI_FORMAT_UNKNOWN;
    srv.Buffer.FirstElement = v.first;
    srv.Buffer.NumElements = v.count;
    srv.Buffer.StructureByteStride = srv.Format == DXGI_FORMAT_UNKNOWN ? ElementSize(v.type) : 0;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += size_t{start[v.resource] + v.element} * increment;
    gpu.device->CreateShaderResourceView(buffers[v.path], &srv, cpu);
  }
  const uint32_t texture_table = start[resource_count - 1];
  for (const auto& [slot, rid] : textures) {
    ID3D12Resource* t = MaskTexture(gpu, masks_dir, rid);
    check(t != nullptr, "mask texture " + std::to_string(rid) + " not made");
    if (t == nullptr) continue;
    keep.push_back(t);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += size_t{texture_table + slot} * increment;
    gpu.device->CreateShaderResourceView(t, nullptr, cpu);
  }
  for (const auto& [name, address] :
       {std::pair{"globals.bin", &game.globals}, std::pair{"groups.bin", &game.groups},
        std::pair{"pixel_globals.bin", &game.pixel_globals}}) {
    ID3D12Resource* cb = gpu.Upload(ff7rt::test::ReadFile(root / name));
    keep.push_back(cb);
    *address = cb->GetGPUVirtualAddress();
  }

  // Ours: the survey record, the arena (status words, the group's table, the rounds' lists), the pool, the requests.
  constexpr uint32_t kArenaBytes = 1u << 20, kTable = 4096, kLists = kTable + 4 * ff7rt::survey::kMaskMaterials;
  constexpr uint32_t kPoolSlots = 2 * ff7rt::survey::kMaskClaims;
  ID3D12Resource* survey = gpu.Uav(ff7rt::survey::kRecordStride);
  ID3D12Resource* arena = gpu.Uav(kArenaBytes);
  ID3D12Resource* pool = gpu.Uav(size_t{kPoolSlots} * ff7rt::survey::kMaskSlotBytes, 0xA5);
  const auto round = [&](uint64_t fp, uint32_t ticket, uint32_t list, uint32_t first_slot) {
    ff7rt::survey::MaskRequest q;
    q.fingerprint = fp;
    q.status_word = 4 * ticket;  // a word each
    q.ticket = ticket;
    q.table = kTable;
    q.list = list;
    q.first_slot = first_slot;
    q.slots = kPoolSlots;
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
  check(first.elements[0].referenced && first.elements[0].fingerprint == fingerprint,
        "element 0 not found with its fingerprint");
  check(first.request_element[0] == 0 && first.request_status[0] == 1, "round 1: the request was not found here");
  const std::vector<uint8_t> bytes = gpu.Read(arena, kArenaBytes);
  const auto word = [&](uint32_t at) { uint32_t v; memcpy(&v, bytes.data() + at, 4); return v; };
  const uint32_t count = std::min(word(kLists), ff7rt::survey::kMaskClaims);
  std::set<std::pair<uint32_t, uint32_t>> got_claims;
  const std::vector<uint8_t> pool_bytes = gpu.Read(pool, size_t{kPoolSlots} * ff7rt::survey::kMaskSlotBytes);
  uint32_t masked = 0, opaque = 0, transparent = 0;
  uint64_t texels = 0, differ = 0, differ_far = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t element = word(kLists + 16 + 8 * i), material = word(kLists + 20 + 8 * i);
    const uint32_t record = word(kLists + 16 + 8 * ff7rt::survey::kMaskClaims + 4 * i);
    got_claims.insert({element, material});
    check(word(kTable + 4 * material) == record, "material " + std::to_string(material) + ": the table's record differs");
    const uint32_t slot = slot_of.count(material) ? slot_of[material] : ~0u;
    const auto mk = masks.find(slot);
    if (mk == masks.end()) continue;
    const std::vector<uint32_t> want = ff7rt::test::ReadArray<uint32_t>(root / ("mask_" + std::to_string(slot) + ".bin"));
    const std::vector<uint32_t> close_to =
        ff7rt::test::ReadArray<uint32_t>(root / ("near_" + std::to_string(slot) + ".bin"));
    const uint32_t n = mk->second.width * mk->second.height;
    bool all = true, any = false;
    const uint8_t* bits = pool_bytes.data() + size_t{i} * ff7rt::survey::kMaskSlotBytes;  // first slot 0
    if (dump != nullptr)
      std::ofstream(std::filesystem::path(dump) / ("got_" + std::to_string(slot) + ".bin"), std::ios::binary)
          .write(reinterpret_cast<const char*>(bits), (size_t{mk->second.width} * mk->second.height + 7) / 8);
    for (uint32_t t = 0; t < n && t / 32 < want.size(); ++t) {
      uint32_t w;
      memcpy(&w, bits + (t / 32) * 4, 4);
      const bool g = (w >> (t % 32) & 1) != 0, e = (want[t / 32] >> (t % 32) & 1) != 0;
      const bool close = t / 32 < close_to.size() && (close_to[t / 32] >> (t % 32) & 1) != 0;
      all = all && g;
      any = any || g;
      ++texels;
      differ += g != e;
      differ_far += g != e && !close;
    }
    const uint32_t expect = all ? ff7rt::survey::kMaskOpaque
                            : !any ? ff7rt::survey::kMaskTransparent
                                   : ff7rt::survey::kMaskMasked | (mk->second.height - 1) << 21 |
                                         (mk->second.width - 1) << 12 | i;
    check(record == expect, "material " + std::to_string(material) + ": record " + std::to_string(record) +
                                ", not " + std::to_string(expect));
    masked += (record & 0xC0000000u) == ff7rt::survey::kMaskMasked;
    opaque += record == ff7rt::survey::kMaskOpaque;
    transparent += record == ff7rt::survey::kMaskTransparent;
  }
  check(got_claims == want_claims, "round 1 claimed " + std::to_string(got_claims.size()) + " materials, not the " +
                                       std::to_string(want_claims.size()) + " the batch draws");
  check(differ_far == 0, std::to_string(differ_far) + " mask texels differ away from the threshold");
  check(differ * 200 <= texels, std::to_string(differ) + " of " + std::to_string(texels) + " mask texels differ");
  std::printf("round 1: %u claims (the batch draws %zu materials), %u masked, %u opaque, %u transparent; %llu of %llu "
              "texels differ from the Python decode, all within six steps of 0.5\n",
              count, want_claims.size(), masked, opaque, transparent, static_cast<unsigned long long>(differ),
              static_cast<unsigned long long>(texels));

  // Round 2: nothing left; a group the dispatch does not reference: not found.
  constexpr uint32_t kList2 = kLists + ff7rt::survey::kMaskListBytes + 256, kList3 = kList2 + ff7rt::survey::kMaskListBytes + 256;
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

  for (auto& [path, b] : buffers) b->Release();
  for (ID3D12Resource* r : keep) r->Release();
  survey->Release();
  arena->Release();
  pool->Release();
  heap->Release();
  ff7rt::survey::Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return wrong == 0 && errors == 0 ? 0 : 1;
}
