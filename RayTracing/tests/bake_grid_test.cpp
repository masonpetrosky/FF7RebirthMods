// Offline check of how we read the game's bake (src/bake_grid.hlsl) on the inputs of its own SampleGI, saved from
// captures (tools/export_dispatch_reference.py's manifests, tests/dispatch_harness.hpp).
// bake_grid_test <dxc folder> <manifest>... [--gbv]
// For each frame:
//   1. SampleGI's shader is recognized: its eight tables and two constant buffers are what the pass reads (Describe).
//   2. The bake at every pixel's own place and normal, by our reading, is what the game's SampleGI wrote into B
//      (within 2% on all but 0.1% of the pixels; there is a bake for us where there is one for the game).
//   3. The grid round the camera (Fill, all of it at once) says at a pixel's place what the bake says there: in the
//      cell that holds it, a level within a factor of 1.3 at the median and of 2 on all but a tenth (a cell is a metre
//      of a wall's surroundings, a pixel a point of it); in the coarse one within 2 and 8.
//   4. Filled a part a frame, the grid is whole after kGridTurns frames and the same; with the camera moved on by
//      half its width, the cells it has left are its new ones; with nothing to do a frame changes nothing but its
//      refresh.
// The time of the whole grid and of a frame's part is printed. Exit code 0 when all holds and the debug layer reports
// no errors.
// SPDX-License-Identifier: MIT

#include "bake_grid.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>
#include <vector>

#include "bake_cells.hpp"
#include "common/dxc.hpp"
#include "compute.hpp"
#include "dispatch_harness.hpp"
#include "gpu.hpp"
#include "kBakeGridExact.h"
#include "view_layout.h"

namespace {

namespace grid = ff7rt::bake_grid;
using ff7rt::test::Gpu;

float Half(const uint8_t* p) {
  uint16_t h;
  memcpy(&h, p, 2);
  const uint32_t e = (h >> 10) & 31, m = h & 1023;
  const float v = e == 0    ? std::ldexp(static_cast<float>(m), -24)
                  : e == 31 ? INFINITY
                            : std::ldexp(static_cast<float>(m | 1024), static_cast<int>(e) - 25);
  return (h & 0x8000) != 0 ? -v : v;
}

float Percentile(std::vector<float> v, double p) {
  if (v.empty()) return 0;
  const size_t i = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i), v.end());
  return v[i];
}

// The milliseconds a list's recorded work takes, the median of a few runs.
class Timer {
 public:
  explicit Timer(Gpu& gpu) : gpu_(gpu) {
    D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap_));
    readback_ = ff7rt::compute::MakeBuffer(gpu.device, D3D12_HEAP_TYPE_READBACK, 256, D3D12_RESOURCE_FLAG_NONE,
                                           D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.queue()->GetTimestampFrequency(&frequency_);
  }
  template <typename Record>
  double Median(int runs, Record&& record) {
    std::vector<float> ms;
    for (int i = 0; i < runs; ++i) {
      gpu_.Run([&](ID3D12GraphicsCommandList* list) {
        list->EndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        record(list);
        ff7rt::compute::UavBarrier(list);
        list->EndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(heap_, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback_, 0);
      });
      void* p = nullptr;
      uint64_t t[2] = {};
      if (SUCCEEDED(readback_->Map(0, nullptr, &p))) {
        memcpy(t, p, sizeof(t));
        readback_->Unmap(0, nullptr);
      }
      ms.push_back(static_cast<float>(static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(frequency_)));
    }
    return Percentile(ms, 0.5);
  }

 private:
  Gpu& gpu_;
  ID3D12QueryHeap* heap_ = nullptr;
  ID3D12Resource* readback_ = nullptr;
  UINT64 frequency_ = 1;
};

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  bool gbv = false;
  std::vector<std::filesystem::path> manifests;
  for (int i = 2; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    else manifests.emplace_back(argv[i]);
  }
  if (argc < 3 || manifests.empty()) {
    std::printf("usage: bake_grid_test <dxc folder> <manifest>... [--gbv]\n");
    return 2;
  }
  ff7rt::test::Checks check;
  Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  ff7r::Dxc dxc;
  const std::filesystem::path dirs[] = {argv[1]};
  if (!dxc.Initialize(dirs, 1, &error)) {
    std::printf("dxcompiler: %s\n", error.c_str());
    return 2;
  }
  if (!grid::Initialize(gpu.device, &error)) {
    std::printf("the grid's pass: %s\n", error.c_str());
    return 2;
  }
  // Exact's root signature: the pass's, and the game's depth and G-buffers A, B and D, a table each.
  D3D12_DESCRIPTOR_RANGE1 ranges[4];
  D3D12_ROOT_PARAMETER1 extra[4];
  for (UINT i = 0; i < 4; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 1,
                 i,
                 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    extra[i] = ff7rt::compute::RootTable(&ranges[i]);
  }
  ID3D12RootSignature* const exact_root = grid::MakeRoot(gpu.device, grid::Reader::kSampleGi, extra, 4, &error);
  ID3D12PipelineState* const exact =
      exact_root == nullptr ? nullptr
                            : ff7rt::compute::MakePipeline(gpu.device, exact_root, kBakeGridExact,
                                                           sizeof(kBakeGridExact), "the exact bake", &error);
  if (exact == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  Timer timer(gpu);

  for (const std::filesystem::path& manifest : manifests) {
    const std::string name = manifest.parent_path().parent_path().filename().string();
    std::printf("== %s\n", name.c_str());
    ff7rt::test::DispatchHarness game;
    if (!game.Load(gpu, manifest, &error, false, grid::kMostEnvironments)) {
      std::printf("harness: %s\n", error.c_str());
      check(false, name + ": not loaded");
      continue;
    }
    // 1. Recognized.
    grid::Bindings bindings;
    std::string why;
    check(grid::Describe(dxc, game.shader().data(), game.shader().size(), grid::Reader::kSampleGi, &bindings, &why),
          name + ": " + why);
    if (!bindings.known) continue;
    grid::Inputs in;
    bool bound = true;
    for (uint32_t t = 0; t < grid::kTables; ++t) {
      uint32_t param = 0, slot = 0;
      bound = bound && game.SlotOf("srv", bindings.tables[t].reg, bindings.tables[t].space, &param, &slot);
      if (bound) in.tables[t] = game.SlotHandle(param, slot);
    }
    in.globals = game.CbvAddress(bindings.globals.reg, bindings.globals.space);
    in.scene_info = game.CbvAddress(bindings.scene_info.reg, bindings.scene_info.space);
    ff7r::Binding view;
    uint32_t pre_exposure_at = 0;
    bound = bound && dxc.FindConstant(game.shader().data(), game.shader().size(), "View", "View_PreExposure", &view,
                                      &pre_exposure_at);
    in.view = game.CbvAddress(view.reg, view.space);
    check(bound && in.globals != 0 && in.scene_info != 0 && in.view != 0, name + ": a binding is not there");
    if (!bound || in.view == 0) continue;
    const std::vector<uint8_t> view_bytes = ff7rt::test::ReadFile(manifest.parent_path() / "cb_Compute_View.bin");
    const auto view_float = [&](size_t at) {
      float f = 0;
      memcpy(&f, view_bytes.data() + at, 4);
      return f;
    };
    const float pre_exposure = view_float(FF7RT_VIEW_PRE_EXPOSURE);

    // 2. Exact, against the game's own dispatch.
    const uint32_t width = game.width(), height = game.height();
    ID3D12Resource* const out = gpu.Uav(size_t{width} * height * 48);
    std::vector<uint8_t> a;
    if (!game.Run(game.shader(), &a, &error, [&](ID3D12GraphicsCommandList* list) {
          list->SetComputeRootSignature(exact_root);
          grid::Inputs mine = in;
          mine.grid = out->GetGPUVirtualAddress();
          grid::Bind(list, mine);
          const uint32_t size[2] = {width, height};
          list->SetComputeRoot32BitConstants(grid::kParamConstants, 2, size, 0);
          const uint32_t slots[4] = {3, 0, 1, 2};  // SampleGI's t3 depth, t0 A, t1 B, t2 D
          for (UINT i = 0; i < 4; ++i)
            list->SetComputeRootDescriptorTable(grid::kParams + i, game.SlotHandle(0, slots[i]));
          list->SetPipelineState(exact);
          list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        })) {
      std::printf("%s\n", error.c_str());
      check(false, name + ": SampleGI did not run");
      continue;
    }
    const std::vector<uint8_t> b = game.UavTexels(1);
    const std::vector<float> ours = gpu.ReadArray<float>(out, size_t{width} * height * 12);
    size_t lit = 0, wrong = 0, valid_unlike = 0;
    std::vector<float> off;
    for (size_t t = 0; t < size_t{width} * height; ++t) {
      const float* const o = &ours[t * 12];
      const bool game_has = Half(&b[t * 8 + 6]) != 0;
      valid_unlike += game_has != (o[3] != 0);
      if (!game_has || o[3] == 0) continue;
      ++lit;
      float most = 0;
      for (int c = 0; c < 3; ++c) {
        const float g = Half(&b[t * 8 + c * 2]), m = o[c] * pre_exposure;
        most = std::max(most, std::fabs(g - m) / std::max(std::max(g, m), 1e-4f));
      }
      off.push_back(most);
      wrong += most > 0.02f;
    }
    std::printf(
        "  the bake at each pixel: %zu of %zu lit, a bake for one of us alone on %zu, off by %.2g at the median "
        "and %.2g at the 99.9th percentile, %zu by more than 2%%\n",
        lit, size_t{width} * height, valid_unlike, Percentile(off, 0.5), Percentile(off, 0.999), wrong);
    check(lit > 1000, name + ": hardly a pixel has a bake");
    check(valid_unlike * 1000 <= lit, name + ": a bake where the game has none, or none where it has one");
    check(wrong * 1000 <= lit, name + ": the bake is not what SampleGI made of it");

    // 3. The whole grid.
    ID3D12Resource* const cells = gpu.Uav(grid::kGridEnd);
    const auto fill = [&](ID3D12GraphicsCommandList* list, uint32_t frame, uint32_t flags, ID3D12Resource* into) {
      ID3D12DescriptorHeap* heaps[] = {game.heap()};
      list->SetDescriptorHeaps(1, heaps);
      grid::Inputs mine = in;
      mine.grid = into->GetGPUVirtualAddress();
      mine.frame = frame;
      mine.flags = flags;
      grid::Record(list, mine);
    };
    gpu.Run([&](ID3D12GraphicsCommandList* list) { fill(list, 0, grid::kGridWholeGrid, cells); });
    const std::vector<uint8_t> whole = gpu.Read(cells, grid::kGridEnd);
    for (uint32_t level = 0; level < grid::kGridLevels; ++level) {
      const float size = level == 0 ? static_cast<float>(grid::kGridFineCm) : static_cast<float>(grid::kGridCoarseCm);
      std::vector<float> ratio;
      size_t past = 0, none = 0, looked = 0;
      for (size_t t = 0; t < size_t{width} * height; t += 7) {
        const float* const o = &ours[t * 12];
        if (o[3] == 0 || !(o[7] > 0)) continue;
        ++looked;
        int cell[3];
        for (int k = 0; k < 3; ++k) cell[k] = static_cast<int>(std::floor(o[4 + k] / size + 0.5f * o[8 + k]));
        const auto c = ff7rt::test::ReadBakeCell(whole, level, cell);
        past += !c.filled;
        if (!c.filled) continue;
        none += !c.baked;
        if (c.baked) ratio.push_back(std::fabs(std::log2(c.Toward(&o[8]) / o[7])));
      }
      std::printf(
          "  the grid of %g m: %zu pixels looked up, %zu past its end, %zu without a bake; off by a factor of "
          "%.2f at the median, %.2f at the 90th percentile\n",
          size / 100, looked, past, none, std::exp2(Percentile(ratio, 0.5)), std::exp2(Percentile(ratio, 0.9)));
      check(ratio.size() * 4 > looked || level == 0, name + ": the coarse grid holds hardly a pixel");
      const bool fine = level == 0;
      check(ratio.size() < 100 || (Percentile(ratio, 0.5) <= std::log2(fine ? 1.3f : 2.0f) &&
                                   Percentile(ratio, 0.9) <= std::log2(fine ? 2.0f : 8.0f)),
            name + ": a grid does not say what the bake says");
      check(none * 20 <= looked, name + ": cells without a bake where the pixels have one");
    }

    // 4. A part a frame; the camera moved on; nothing to do.
    ID3D12Resource* const parts = gpu.Uav(grid::kGridEnd);
    for (uint32_t frame = 0; frame < grid::kGridTurns; ++frame)
      gpu.Run([&](ID3D12GraphicsCommandList* list) { fill(list, frame, 0, parts); });
    std::vector<uint8_t> now = gpu.Read(parts, grid::kGridEnd);
    check(memcmp(now.data() + grid::kGridCellsAt, whole.data() + grid::kGridCellsAt,
                 grid::kGridEnd - grid::kGridCellsAt) == 0,
          name + ": the grid filled a part a frame is not the whole one");
    const double whole_ms = timer.Median(
        9, [&](ID3D12GraphicsCommandList* list) { fill(list, 0, grid::kGridWholeGrid | grid::kGridAfresh, parts); });
    const double look_ms =
        timer.Median(9, [&](ID3D12GraphicsCommandList* list) { fill(list, 0, grid::kGridWholeGrid, parts); });
    uint32_t frame = 0;
    const double part_ms = timer.Median(33, [&](ID3D12GraphicsCommandList* list) { fill(list, frame++, 0, parts); });
    std::printf("  all of it afresh %.3f ms, all of it looked at %.3f ms, a frame's part %.3f ms\n", whole_ms, look_ms,
                part_ms);
    now = gpu.Read(parts, grid::kGridEnd);
    check(memcmp(now.data() + grid::kGridCellsAt, whole.data() + grid::kGridCellsAt,
                 grid::kGridEnd - grid::kGridCellsAt) == 0,
          name + ": the grid done again is another");
    {
      std::vector<uint8_t> moved = view_bytes;
      moved.resize((moved.size() + 255) & ~size_t{255});
      float pre[3];
      memcpy(pre, moved.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
      pre[0] -= 3200;  // the camera 32 m on: a quarter of the fine grid
      memcpy(moved.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, pre, 12);
      ID3D12Resource* const moved_view = gpu.Upload(moved);
      grid::Inputs mine = in;
      mine.view = moved_view->GetGPUVirtualAddress();
      const auto run = [&](uint32_t frames, uint32_t flags, ID3D12Resource* into) {
        for (uint32_t f = 0; f < frames; ++f)
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ID3D12DescriptorHeap* heaps[] = {game.heap()};
            list->SetDescriptorHeaps(1, heaps);
            mine.grid = into->GetGPUVirtualAddress();
            mine.frame = f;
            mine.flags = flags;
            grid::Record(list, mine);
          });
      };
      run(grid::kGridTurns, 0, parts);
      ID3D12Resource* const there = gpu.Uav(grid::kGridEnd);
      run(1, grid::kGridWholeGrid, there);
      const std::vector<uint8_t> followed = gpu.Read(parts, grid::kGridEnd), anew = gpu.Read(there, grid::kGridEnd);
      check(memcmp(followed.data() + grid::kGridCellsAt, anew.data() + grid::kGridCellsAt,
                   grid::kGridEnd - grid::kGridCellsAt) == 0,
            name + ": the grid that followed the camera is not the one made there");
      size_t kept = 0;
      for (size_t at = grid::kGridCellsAt; at < grid::kGridCellsAt + size_t{grid::kGridCells} * 8; at += 8)
        kept += memcmp(followed.data() + at, whole.data() + at, 8) == 0;
      std::printf("  the camera 32 m on: %.0f%% of the fine cells as they were\n",
                  100.0 * static_cast<double>(kept) / grid::kGridCells);
      moved_view->Release();
      there->Release();
    }
    out->Release();
    cells->Release();
    parts->Release();
  }
  const UINT64 errors = gpu.DebugErrors();
  check(errors == 0, std::to_string(errors) + " debug layer errors");
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
