// Offline test of the whole capture (src/capture_manager.cpp) over simulated frames on fake game tables
// (tests/fake_game.hpp): each frame one command list with one dispatch of each pass kind, as the Kalm chain
// 2570/2600/2622 and its base pass 11450 left them, and the base pass's scene depth and View for the check.
// The manager surveys, finds the two groups (global 12 and 13), copies their culling, LOD and meshlet arrays, cuts
// them, sizes and decodes them through the base pass's tables, reads the prefabs back, builds a BLAS per prefab and,
// once asked, the TLAS and the check. Then:
//   - every copied array must equal the game's view bit for bit;
//   - every mesh's cut must be the Python cut (tools/export_cut_reference.py with CHAIN=2570,2600,2622);
//   - every mesh's decoded triangles must be the Python decode of that cut from the base pass's own arrays, as a count
//     and a hash of the sorted triangles (tools/export_chain_reference.py);
//   - the check must run and report (its counters printed; with --image its distances are written for an image).
// manager_test <survey reference> <cut reference> <chain reference file> <depth dump folder> <View cbuffer file>
//              [--gbv] [--image <file>]
// Exit code 0 when all of it holds within 120 frames and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "fake_game.hpp"

namespace {

uint64_t Fnv(const std::vector<std::vector<uint8_t>>& chunks) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (const auto& c : chunks)
    for (const uint8_t b : c) {
      h ^= b;
      h *= 0x100000001b3ull;
    }
  return h;
}

// The saved D32S8 depth (8 bytes a pixel: float depth, stencil, padding) as an R32_FLOAT texture in
// NON_PIXEL_SHADER_RESOURCE state, the depth plane's state at the base pass.
ID3D12Resource* DepthTexture(ff7rt::test::Gpu& gpu, const std::filesystem::path& folder, uint32_t* width,
                             uint32_t* height) {
  std::ifstream info(folder / "depth_11450.json");
  std::string json((std::istreambuf_iterator<char>(info)), std::istreambuf_iterator<char>());
  const auto number = [&](const char* key) {
    const size_t at = json.find(key);
    return at == std::string::npos ? 0u : static_cast<uint32_t>(std::stoul(json.substr(json.find(':', at) + 1)));
  };
  *width = number("\"width\"");
  *height = number("\"height\"");
  const std::vector<uint8_t> raw = ff7rt::test::ReadFile(folder / "depth_11450.bin");
  if (*width == 0 || raw.size() < size_t{*width} * *height * 8) return nullptr;
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = *width;
  desc.Height = *height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R32_FLOAT;
  desc.SampleDesc.Count = 1;
  ID3D12Resource* texture = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&texture))))
    return nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
  UINT64 total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
  std::vector<uint8_t> pixels(static_cast<size_t>(total));
  for (uint32_t y = 0; y < *height; ++y)
    for (uint32_t x = 0; x < *width; ++x)
      memcpy(pixels.data() + size_t{y} * footprint.Footprint.RowPitch + size_t{x} * 4,
             raw.data() + (size_t{y} * *width + x) * 8, 4);
  ID3D12Resource* upload = gpu.Upload(pixels);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    dst.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    src.PlacedFootprint = footprint;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = texture;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);
  });
  upload->Release();
  return texture;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 6) {
    std::printf("usage: manager_test <survey reference> <cut reference> <chain reference> <depth folder> "
                "<View cbuffer> [--gbv] [--image <file>]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  const std::filesystem::path cut_root = argv[2];
  bool gbv = false;
  std::string image_path;
  for (int i = 6; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image_path = argv[++i];
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  ff7rt::test::FakeGame game;
  if (!game.Build(gpu, argv[1], &error)) {
    std::printf("fake game: %s\n", error.c_str());
    return 2;
  }
  uint32_t width = 0, height = 0;
  ID3D12Resource* depth = DepthTexture(gpu, argv[4], &width, &height);
  ID3D12Resource* view = gpu.Upload(ff7rt::test::ReadFile(argv[5]));
  if (depth == nullptr) {
    std::printf("no depth in %s\n", argv[4]);
    return 2;
  }
  ff7rt::capture::DepthInfo depth_info;
  depth_info.depth = depth;
  depth_info.srv_format = DXGI_FORMAT_R32_FLOAT;
  depth_info.view = view->GetGPUVirtualAddress();
  depth_info.globals = game.bindings[static_cast<int>(ff7rt::PassKind::kBase)].globals;

  ff7rt::capture::Manager manager;
  ff7rt::capture::Settings settings;
  settings.copies_mb = 64;
  settings.work_mb = 64;
  settings.soup_mb = 128;
  settings.blas_mb = 256;
  settings.scratch_mb = 128;
  settings.survey_every = 2;
  settings.max_instances = 1 << 16;
  settings.check_image = !image_path.empty();
  if (!manager.Initialize(gpu.device, settings, &error)) {
    std::printf("manager: %s\n", error.c_str());
    return 1;
  }
  ID3D12Fence* idle = nullptr;
  gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&idle));
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const auto& elements = game.expected[static_cast<int>(ff7rt::PassKind::kCulling)].elements;

  ff7rt::capture::ListWork work;
  int frame = 0;
  bool requested = false;
  std::vector<ff7rt::capture::CheckResult> checks;
  for (; frame < 120 && checks.empty(); ++frame) {
    ID3D12CommandAllocator* allocator = nullptr;
    gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    ID3D12GraphicsCommandList* list = nullptr;
    gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list));
    list->SetDescriptorHeaps(1, &game.heap);
    for (const ff7rt::PassKind kind : {ff7rt::PassKind::kCulling, ff7rt::PassKind::kLod, ff7rt::PassKind::kMeshlet})
      if (manager.Wants(kind)) manager.AtChainDispatch(list, &work, game.bindings[static_cast<int>(kind)]);
    if (manager.Wants(ff7rt::PassKind::kBase))
      manager.AtBaseDispatch(&work, game.bindings[static_cast<int>(ff7rt::PassKind::kBase)], game.heap, depth_info);
    manager.AtClose(list, &work);
    list->Close();
    manager.AtExecute(gpu.queue(), &work);
    ID3D12CommandList* lists[] = {list};
    gpu.queue()->ExecuteCommandLists(1, lists);
    manager.AtPresent();
    gpu.queue()->Signal(idle, frame + 1);
    idle->SetEventOnCompletion(frame + 1, event);
    WaitForSingleObject(event, 60000);
    list->Release();
    allocator->Release();
    for (const std::string& line : manager.Report())
      if (line.rfind("Capture:", 0) != 0) std::printf("frame %d: %s\n", frame, line.c_str());
    bool ready = !elements.empty();
    for (const auto& [e, x] : elements) ready = ready && manager.Ready(x.fingerprint);
    if (ready && !requested) {
      manager.RequestCheck();
      requested = true;
    }
    for (auto& c : manager.TakeChecks()) checks.push_back(std::move(c));
  }
  manager.AtPresent();
  const std::vector<std::string> last = manager.Report();
  if (!last.empty()) std::printf("%s\n", last[0].c_str());

  int wrong = 0;
  const auto check = [&](bool ok, const std::string& what) {
    if (!ok && ++wrong <= 10) std::printf("  %s\n", what.c_str());
  };
  check(requested, "the groups never got their BLASes");
  check(!checks.empty(), "no check result");
  check(manager.group_count() == elements.size(), "groups found: " + std::to_string(manager.group_count()));
  // The chain reference: group, mesh, triangle count, hash.
  std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint64_t>> chain;
  {
    std::ifstream file(argv[3]);
    uint32_t g, m, n;
    std::string hash;
    while (file >> g >> m >> n >> hash) chain[{g, m}] = {n, std::stoull(hash, nullptr, 16)};
  }
  check(!chain.empty(), "no chain reference");
  size_t compared_bytes = 0, meshes_cut = 0, meshes_decoded = 0, triangles_compared = 0;
  for (const auto& [e, x] : elements) {
    // Every copied array, bit for bit.
    const struct {
      ff7rt::PassKind kind;
      uint32_t first, last;
    } copies[] = {{ff7rt::PassKind::kCulling, 0, 3}, {ff7rt::PassKind::kLod, 1, 2}, {ff7rt::PassKind::kMeshlet, 1, 2}};
    for (const auto& c : copies) {
      size_t resources = 0;
      ff7rt::PassResources(c.kind, &resources);
      const uint32_t first_array = static_cast<uint32_t>(resources) - ff7rt::survey::ArrayCount(c.kind) - 1;
      for (uint32_t a = c.first; a <= c.last; ++a) {
        uint32_t offset = 0, bytes = 0;
        const ff7rt::test::FakeView* v = game.View(c.kind, first_array + a, e);
        if (!manager.CopyOf(x.fingerprint, c.kind, a, &offset, &bytes) || v == nullptr) {
          check(false, "group " + std::to_string(e) + " " + ff7rt::PassName(c.kind) + " array " + std::to_string(a) +
                           ": no copy");
          continue;
        }
        const std::vector<uint8_t> copied = gpu.Read(manager.copies(), size_t{offset} + bytes);
        check(bytes == v->count * ff7rt::survey::DwordsPerElement(c.kind, a) * 4 &&
                  memcmp(copied.data() + offset, game.ViewBytes(*v), bytes) == 0,
              "group " + std::to_string(e) + " " + ff7rt::PassName(c.kind) + " array " + std::to_string(a) +
                  " differs");
        compared_bytes += bytes;
      }
    }
    // The cut, mesh by mesh, against the Python cut.
    ff7rt::capture::Manager::CutView cut;
    if (!manager.CutOf(x.fingerprint, &cut)) {
      check(false, "group " + std::to_string(e) + " not cut");
      continue;
    }
    const std::vector<uint32_t> expected =
        ff7rt::test::ReadArray<uint32_t>(cut_root / ("g" + std::to_string(e) + "_expected.bin"));
    const std::vector<uint8_t> runs = gpu.Read(manager.work_buffer(), size_t{cut.runs} + 16 * cut.mesh_count);
    const std::vector<uint8_t> entries = gpu.Read(manager.work_buffer(), size_t{cut.entries} + 8 * cut.capacity);
    size_t at = 1;
    int cut_wrong = 0;
    for (uint32_t m = 0; m < cut.mesh_count && at < expected.size(); ++m) {
      const uint32_t n = expected[at];
      std::vector<uint32_t> want(expected.begin() + at + 1, expected.begin() + at + 1 + n);
      at += 1 + n;
      uint32_t got_n, got_base;
      memcpy(&got_n, runs.data() + cut.runs + 16 * m, 4);
      memcpy(&got_base, runs.data() + cut.runs + 16 * m + 4, 4);
      std::vector<uint32_t> got;
      for (uint32_t i = 0; i < got_n && got_base + i < cut.capacity; ++i) {
        uint32_t pair[2];
        memcpy(pair, entries.data() + cut.entries + 8 * (size_t{got_base} + i), 8);
        got.push_back(pair[1]);
      }
      std::sort(got.begin(), got.end());
      cut_wrong += got != want;
      ++meshes_cut;
    }
    check(cut_wrong == 0, "group " + std::to_string(e) + ": " + std::to_string(cut_wrong) + " meshes cut wrong");
    // The decode, mesh by mesh, against the Python decode of the cut.
    uint32_t first = 0;
    std::vector<uint32_t> triangles;
    if (!manager.SoupOf(x.fingerprint, &first, &triangles)) {
      check(false, "group " + std::to_string(e) + " not decoded");
      continue;
    }
    uint64_t total = 0;
    for (const uint32_t t : triangles) total += t;
    const std::vector<uint8_t> soup = gpu.Read(manager.soup(), (size_t{first} + total) * 36);
    int decode_wrong = 0;
    uint64_t base = first;
    for (uint32_t m = 0; m < triangles.size(); ++m) {
      std::vector<std::vector<uint8_t>> tris(triangles[m]);
      for (uint32_t t = 0; t < triangles[m]; ++t)
        tris[t].assign(soup.begin() + (base + t) * 36, soup.begin() + (base + t + 1) * 36);
      base += triangles[m];
      std::sort(tris.begin(), tris.end());
      const auto want = chain.find({e, m});
      const bool ok = want != chain.end() && want->second.first == triangles[m] && want->second.second == Fnv(tris);
      if (!ok && ++decode_wrong <= 2)
        std::printf("  group %u mesh %u: %u triangles, expected %u\n", e, m, triangles[m],
                    want != chain.end() ? want->second.first : 0);
      ++meshes_decoded;
      triangles_compared += triangles[m];
    }
    check(decode_wrong == 0,
          "group " + std::to_string(e) + ": " + std::to_string(decode_wrong) + " meshes decoded wrong");
    std::printf("group %u (%016llx): copies identical, cut %u meshes, %u meshlets; decoded %llu triangles, %d meshes "
                "differ\n",
                e, static_cast<unsigned long long>(x.fingerprint), cut.mesh_count, cut.counters[0],
                static_cast<unsigned long long>(total), decode_wrong);
  }
  if (!checks.empty() && !image_path.empty() && !checks[0].image.empty()) {
    std::ofstream out(image_path, std::ios::binary);
    const uint32_t header[2] = {checks[0].samples_x, checks[0].samples_y};
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(reinterpret_cast<const char*>(checks[0].image.data()), checks[0].image.size() * 4);
    std::printf("check image: %u x %u samples -> %s\n", header[0], header[1], image_path.c_str());
  }
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = wrong == 0 && errors == 0;
  std::printf("%d frames, %zu bytes of copies compared, %zu meshes cut, %zu meshes and %zu triangles decoded; debug "
              "layer errors: %llu%s\n%s\n",
              frame, compared_bytes, meshes_cut, meshes_decoded, triangles_compared,
              static_cast<unsigned long long>(errors), gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  manager.Shutdown();
  depth->Release();
  view->Release();
  idle->Release();
  CloseHandle(event);
  return pass ? 0 : 1;
}
