// Development trial. Run with the game closed.
// SPDX-License-Identifier: MIT
#include "marker_trial.hpp"

#include <fstream>

#include "rr_harness.hpp"
int main(int argc, char** argv) {
  rrtest::Gpu gpu;
  if (!gpu.Create() || !marker_trial::trial.Init(gpu.list.Get())) return 2;
  int errors = 0;
  auto check = [&](bool ok, const char* text) {
    if (!ok) {
      printf("FAIL %s\n", text);
      errors++;
    }
  };
  for (int h : {1080, 1440, 2160}) {
    const int w = h * 16 / 9, cy = h / 4;
    auto scale = [&](int n) { return (n * h + 1080) / 2160; };
    constexpr auto copy = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    auto tex = [&](DXGI_FORMAT f) {
      return rrtest::Texture(gpu.device.Get(), w, h, f, D3D12_RESOURCE_FLAG_NONE, copy, L"test");
    };
    auto index = [&](int x, int y) { return y * w + x; };
    std::vector<uint32_t> bg(w * h, 0xc0000000);
    auto ui = tex(DXGI_FORMAT_B8G8R8A8_TYPELESS);
    auto frame = tex(DXGI_FORMAT_R10G10B10A2_UNORM);
    auto submit = [&](const std::vector<uint32_t>& src) {
      rrtest::Upload(gpu, ui.Get(), src, common);
      marker_trial::trial.Run(gpu.list.Get(), ui.Get(), common, true);
      return rrtest::ReadBack(gpu, ui.Get(), common);
    };
    auto show = [&]() {
      rrtest::Upload(gpu, frame.Get(), bg, common);
      marker_trial::trial.Run(gpu.list.Get(), frame.Get(), common, false);
      return rrtest::ReadBack(gpu, frame.Get(), common);
    };
    auto put = [&](std::vector<uint32_t>& src, int cx, int center) {
      int r = scale(22);
      for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++)
          if (abs(x) + abs(y) <= r) src[index(cx + x, center + y)] = 0xffffff;
      for (int y = scale(28); y <= scale(190); y++)
        for (int x = -scale(2); x <= scale(2); x++)
          if (y <= scale(28) + scale(4) || !x) src[index(cx + x, center + y)] = 0xffffff;
    };
    for (int rate : {2, 3, 4, 5, 6}) {
      printf("%dx%d %dx\n", w, h, rate);
      const int gap = scale(36), step = scale(12);
      for (int f = 0; f < 4; f++) {
        int cx = 100 + f * step;
        std::vector<uint32_t> src(w * h, 0xff000000);
        put(src, cx, cy);
        put(src, cx + gap, cy);
        put(src, w - 100, h - scale(205));
        put(src, w / 2, cy);
        src[index(w / 2 + scale(6), cy + scale(75))] = 0xffffff;
        auto clean = submit(src);
        if (f < 2) check(clean == src, "pass through until cadence is stable");
        else {
          check(clean[index(cx, cy)] == 0xff000000 && clean[index(cx + gap, cy)] == 0xff000000, "pair extracted");
          check(clean[index(w - 100, h - scale(205))] == 0xff000000, "far edge");
          check(clean[index(w / 2, cy)] == 0xffffff, "touching UI stays intact");
        }
        for (int k = 1; k <= rate; k++) {
          auto got = show();
          if (f < 2) {
            check(got == bg, "no redraw during warmup");
            continue;
          }
          check(int(got[0] & 1023) == k - 1 && int(got[1] & 1023) == rate && (got[3] & 1023) == 3, "phase and count");
          int shift = static_cast<int>(std::nearbyint(float(step) * (rate - k) / rate));
          bool ok = true;
          for (int x = 50; x < 300; x++)
            ok &= (got[index(x, cy + scale(50))] != bg[0]) == (x == cx - shift || x == cx - shift + gap);
          check(ok, "two stems at interpolated positions");
          check(got[index(cx - shift + gap / 2, cy)] != bg[0], "shared area visible");
        }
      }
      // Preserve completed groups for the disappearance test. Exercise an
      // extra present at the final rate before changing dimensions.
      if (rate == 6) check(show() == bg, "no stale redraw after extra present");
      std::vector<uint32_t> empty(w * h, 0xff000000);
      check(submit(empty) == empty, "disappearance");
      auto gone = show();
      check(gone[3] == bg[0] && gone[index(w - 100, h - scale(205))] == bg[0], "no stale marker");
      // Short batch before the next rate invalidates the previous motion.
    }
    if (argc == 2 && h == 2160) {
      std::vector<uint32_t> src(w * h, 0xff000000);
      std::ifstream f(argv[1], std::ios::binary);
      for (int row = 0; row < 896; row++) f.read(reinterpret_cast<char*>(&src[index(1536, 640 + row)]), 1920 * 4);
      if (!f) return 3;
      submit(src);
      show();
      show();
      submit(src);
      show();
      show();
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
  }
  printf("%d mismatches, %d device errors\n", errors, gpu.errors);
  return (gpu.errors || errors) ? 1 : 0;
}
