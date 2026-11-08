// Offline test of the capture manager (src/capture_manager.cpp) over simulated frames on fake game tables
// (tests/fake_game.hpp): each frame one command list with one dispatch of each pass kind, as the Kalm chain
// 2570/2600/2622 and its base pass 11450 left them. The manager surveys, finds the two groups, copies their culling,
// LOD and meshlet arrays, cuts them, and reads it all back through its own fences. Then every copied array must equal
// the game's view bit for bit and every mesh's cut the Python cut (tools/export_cut_reference.py with
// CHAIN=2570,2600,2622).
// manager_test <survey reference folder> <cut reference folder> [--gbv]. Exit code 0 when all of it holds within 60
// frames and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "fake_game.hpp"

int main(int argc, char** argv) {
  if (argc < 3) {
    std::printf("usage: manager_test <survey reference folder> <cut reference folder> [--gbv]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  const std::filesystem::path cut_root = argv[2];
  const bool gbv = argc > 3 && std::string(argv[3]) == "--gbv";
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  ff7rt::test::FakeGame game;
  if (!game.Build(gpu, argv[1], &error)) {
    std::printf("fake game: %s\n", error.c_str());
    return 2;
  }
  ff7rt::capture::Manager manager;
  ff7rt::capture::Settings settings;
  settings.arena_mb = 64;
  settings.survey_every = 2;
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
  bool all_cut = false;
  for (; frame < 60 && !all_cut; ++frame) {
    ID3D12CommandAllocator* allocator = nullptr;
    gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    ID3D12GraphicsCommandList* list = nullptr;
    gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list));
    list->SetDescriptorHeaps(1, &game.heap);
    for (const ff7rt::PassKind kind : {ff7rt::PassKind::kCulling, ff7rt::PassKind::kLod, ff7rt::PassKind::kMeshlet})
      if (manager.Wants(kind)) manager.AtChainDispatch(list, &work, game.bindings[static_cast<int>(kind)]);
    if (manager.Wants(ff7rt::PassKind::kBase))
      manager.AtBaseDispatch(&work, game.bindings[static_cast<int>(ff7rt::PassKind::kBase)], game.heap);
    manager.AtClose(list, &work);
    list->Close();
    manager.AtExecute(gpu.queue(), &work);
    ID3D12CommandList* lists[] = {list};
    gpu.queue()->ExecuteCommandLists(1, lists);
    manager.AtPresent();
    gpu.queue()->Signal(idle, frame + 1);
    idle->SetEventOnCompletion(frame + 1, event);
    WaitForSingleObject(event, 30000);
    list->Release();
    allocator->Release();
    for (const std::string& line : manager.Report())
      if (line.rfind("Capture:", 0) != 0) std::printf("frame %d: %s\n", frame, line.c_str());
    all_cut = !elements.empty();
    for (const auto& [e, x] : elements) {
      ff7rt::capture::Manager::CutView view;
      all_cut = all_cut && manager.CutOf(x.fingerprint, &view);
    }
  }
  manager.AtPresent();  // process the last frame's records
  const std::vector<std::string> last = manager.Report();
  if (!last.empty()) std::printf("%s\n", last[0].c_str());

  int wrong = 0;
  const auto check = [&](bool ok, const std::string& what) {
    if (!ok && ++wrong <= 8) std::printf("  %s\n", what.c_str());
  };
  check(all_cut, "not every group was cut within 60 frames");
  check(manager.group_count() == elements.size(), "groups found: " + std::to_string(manager.group_count()));
  size_t compared_bytes = 0, meshes_checked = 0;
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
        const ff7rt::test::FakeView* view = game.View(c.kind, first_array + a, e);
        if (!manager.CopyOf(x.fingerprint, c.kind, a, &offset, &bytes) || view == nullptr) {
          check(false, "group " + std::to_string(e) + " " + ff7rt::PassName(c.kind) + " array " + std::to_string(a) +
                           ": no copy");
          continue;
        }
        const std::vector<uint8_t> arena = gpu.Read(manager.arena(), size_t{offset} + bytes);
        check(bytes == view->count * ff7rt::survey::DwordsPerElement(c.kind, a) * 4 &&
                  memcmp(arena.data() + offset, game.ViewBytes(*view), bytes) == 0,
              "group " + std::to_string(e) + " " + ff7rt::PassName(c.kind) + " array " + std::to_string(a) +
                  " differs");
        compared_bytes += bytes;
      }
    }
    // The cut, mesh by mesh, against the Python cut.
    ff7rt::capture::Manager::CutView cut;
    if (!manager.CutOf(x.fingerprint, &cut)) continue;
    const std::vector<uint32_t> expected =
        ff7rt::test::ReadArray<uint32_t>(cut_root / ("g" + std::to_string(e) + "_expected.bin"));
    const std::vector<uint8_t> runs = gpu.Read(manager.arena(), size_t{cut.runs} + 16 * cut.mesh_count);
    const std::vector<uint8_t> entries = gpu.Read(manager.arena(), size_t{cut.entries} + 8 * cut.capacity);
    check(!expected.empty() && expected[0] == cut.mesh_count, "group " + std::to_string(e) + " mesh count");
    size_t at = 1;
    int meshes_wrong = 0;
    for (uint32_t m = 0; m < cut.mesh_count && at < expected.size(); ++m) {
      const uint32_t n = expected[at];
      std::vector<uint32_t> want(expected.begin() + at + 1, expected.begin() + at + 1 + n);
      at += 1 + n;
      uint32_t got_n, got_base;
      memcpy(&got_n, runs.data() + cut.runs + 16 * m, 4);
      memcpy(&got_base, runs.data() + cut.runs + 16 * m + 4, 4);
      std::vector<uint32_t> got;
      bool own = true;
      for (uint32_t i = 0; i < got_n && got_base + i < cut.capacity; ++i) {
        uint32_t pair[2];
        memcpy(pair, entries.data() + cut.entries + 8 * (size_t{got_base} + i), 8);
        own = own && pair[0] == m;
        got.push_back(pair[1]);
      }
      std::sort(got.begin(), got.end());
      meshes_wrong += got != want || !own;
      ++meshes_checked;
    }
    check(meshes_wrong == 0, "group " + std::to_string(e) + ": " + std::to_string(meshes_wrong) + " meshes cut wrong");
    std::printf("group %u (%016llx): copies identical, cut %u meshes, %u meshlets, %d meshes differ\n", e,
                static_cast<unsigned long long>(x.fingerprint), cut.mesh_count, cut.counters[0], meshes_wrong);
  }
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = wrong == 0 && errors == 0;
  std::printf("%d frames, %zu bytes of copies compared, %zu meshes cut; debug layer errors: %llu%s\n%s\n", frame,
              compared_bytes, meshes_checked, static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  manager.Shutdown();
  idle->Release();
  CloseHandle(event);
  return pass ? 0 : 1;
}
