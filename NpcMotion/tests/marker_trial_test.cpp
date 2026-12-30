// Development trial. Run with the game closed.
// SPDX-License-Identifier: MIT
#include "marker_trial.hpp"

#include <fstream>

#include "rr_harness.hpp"
int main(int argc, char** argv) {
  rrtest::Gpu gpu;
  if (!gpu.Create() || !marker_trial::trial.Init(gpu.list.Get())) return 2;
  constexpr int w = 3840, h = 2160, cy = 950;
  constexpr auto copy = D3D12_RESOURCE_STATE_COPY_DEST;
  constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
  auto tex = [&](DXGI_FORMAT f) {
    return rrtest::Texture(gpu.device.Get(), w, h, f, D3D12_RESOURCE_FLAG_NONE, copy, L"test");
  };
  int errors = 0;
  auto check = [&](bool ok, const char* text) {
    if (!ok) {
      printf("FAIL %s\n", text);
      errors++;
    }
  };
  auto index = [](int x, int y) { return y * w + x; };
  std::vector<uint32_t> bg(w * h, 0xc0000000);
  for (int cx : {2500, 2512, 2524, 0, 2508}) {
    auto ui = tex(DXGI_FORMAT_B8G8R8A8_TYPELESS);
    std::vector<uint32_t> src(w * h, 0xff000000);
    if (cx) {
      for (int y = -22; y <= 22; y++)
        for (int x = -22; x <= 22; x++)
          if (abs(x) + abs(y) <= 22) src[index(cx + x, cy + y)] = 0xffffff;
      for (int y = 28; y <= 190; y++)
        for (int x = -2; x <= 2; x++)
          if (y < 34 || !x) src[index(cx + x, cy + y)] = 0xffffff;
    }
    const bool overlap = cx == 2508;
    if (overlap) src[index(cx + 6, cy + 75)] = 0xffffff;
    src[index(2000, cy)] = 0x00808080;
    rrtest::Upload(gpu, ui.Get(), src, common);
    marker_trial::trial.Run(gpu.list.Get(), ui.Get(), common, true);
    auto clean = rrtest::ReadBack(gpu, ui.Get(), common);
    check(clean[index(2000, cy)] == 0x00808080, "unrelated HUD");
    if (overlap) {
      check(clean == src, "touching UI stays intact");
      continue;
    }
    if (cx) check(clean[index(cx, cy)] == 0xff000000 && clean[index(cx, cy + 50)] == 0xff000000, "clean input");
    for (int present = 0; present < (cx == 2512 ? 3 : 2); present++) {
      auto frame = tex(DXGI_FORMAT_R10G10B10A2_UNORM);
      rrtest::Upload(gpu, frame.Get(), bg, common);
      marker_trial::trial.Run(gpu.list.Get(), frame.Get(), common, false);
      auto got = rrtest::ReadBack(gpu, frame.Get(), common);
      if (present == 2) {
        check(got == bg, "no stale redraw after pair");
        continue;
      }
      int expected = cx == 2512 && !present ? 2506 : cx;
      for (int x = 2470; x <= 2540; x++)
        check((got[index(x, cy + 50)] != bg[0]) == (x == expected), "one stem at correct location");
      check((got[index(1536, 640)] != bg[0]) == !present, "phase");
    }
  }
  if (argc == 2) {
    auto ui = tex(DXGI_FORMAT_B8G8R8A8_TYPELESS);
    std::vector<uint32_t> src(w * h, 0xff000000);
    std::ifstream f(argv[1], std::ios::binary);
    for (int row = 0; row < 896; row++) f.read(reinterpret_cast<char*>(&src[index(1536, 640 + row)]), 1920 * 4);
    if (!f) return 3;
    rrtest::Upload(gpu, ui.Get(), src, common);
    marker_trial::trial.Run(gpu.list.Get(), ui.Get(), common, true);
    auto clean = rrtest::ReadBack(gpu, ui.Get(), common);
    int before = 0, after = 0;
    for (size_t k = 0; k < src.size(); k++) {
      before += src[k] != 0xff000000;
      after += clean[k] != 0xff000000;
    }
    printf("marker pixels before %d after %d\n", before, after);
    check(after < before, "isolated marker removed");
  }
  printf("%d mismatches, %d device errors\n", errors, gpu.errors);
  return (gpu.errors || errors) ? 1 : 0;
}
