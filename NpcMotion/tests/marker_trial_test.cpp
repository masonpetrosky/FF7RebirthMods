// Development trial. Run with the game closed.
// SPDX-License-Identifier: MIT
#include "marker_trial.hpp"

#include <fstream>

#include "rr_harness.hpp"

// Timestamp an entire group, excluding upload, readback and restoration of the input.
// Interleave two empty controls with the active path to expose timestamp noise.
bool Benchmark(rrtest::Gpu& gpu, ID3D12Resource* ui, ID3D12Resource* frame, const std::vector<uint32_t>& src) {
  using marker_trial::ComPtr;
  constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
  constexpr auto stamp = D3D12_QUERY_TYPE_TIMESTAMP;
  D3D12_QUERY_HEAP_DESC desc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 6, 0};
  ComPtr<ID3D12QueryHeap> clock;
  UINT64 ticks = 0;
  if (FAILED(gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&clock))) ||
      FAILED(gpu.queue->GetTimestampFrequency(&ticks)) || !ticks)
    return false;
  const auto times = rrtest::Buffer(gpu.device.Get(), 48, D3D12_HEAP_TYPE_READBACK);
  auto* list = gpu.list.Get();
  for (unsigned rate : {2u, 4u, 6u}) {
    std::vector<double> samples[5];
    for (int i = 0; i < 36; i++) {
      rrtest::Upload(gpu, ui, src.data(), 4, common, common);
      auto mark = [&](UINT n) { list->EndQuery(clock.Get(), stamp, n); };
      mark(0);
      mark(1);
      mark(2);
      marker_trial::trial.Run(list, ui, common, true);
      mark(3);
      for (unsigned k = 0; k < rate; k++) marker_trial::trial.Run(list, frame, common, false);
      mark(4);
      mark(5);
      list->ResolveQueryData(clock.Get(), stamp, 0, 6, times.Get(), 0);
      gpu.Submit();
      UINT64* t = nullptr;
      if (FAILED(times->Map(0, nullptr, reinterpret_cast<void**>(&t)))) return false;
      if (i >= 4) {
        auto ms = [&](int a, int b) { return double(t[b] - t[a]) * 1000.0 / double(ticks); };
        samples[0].push_back(ms(0, 1));
        samples[1].push_back(ms(4, 5));
        samples[2].push_back(ms(2, 3));
        samples[3].push_back(ms(3, 4) / rate);
        samples[4].push_back(ms(2, 4));
      }
      times->Unmap(0, nullptr);
    }
    for (auto& v : samples) std::sort(v.begin(), v.end());
    printf("4K %ux GPU ms controls %.4f %.4f Slate %.3f present %.3f group %.3f p95 %.3f\n", rate, samples[0][16],
           samples[1][16], samples[2][16], samples[3][16], samples[4][16], samples[4][30]);
  }
  return true;
}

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
          if (cx + x >= 0 && cx + x < w && abs(x) + abs(y) <= r) src[index(cx + x, center + y)] = 0xffffff;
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
    if (h == 2160) {
      auto& trial = marker_trial::trial;
      auto batch = [&](int rate, int cx, UINT64 opts, UINT64 cut, bool inCut, bool active, bool obstruct) {
        trial.Observe(opts, rate, cut, inCut);
        std::vector<uint32_t> src(w * h, 0xff000000);
        put(src, cx, cy);
        // A detached dot under the stem, plus a HUD rule away from the diamond.
        src[index(cx, cy + 250)] = 0x00ff00ff;
        for (int x = 70; x < 500; x++) src[index(x, cy - 100)] = 0x00112233;
        if (obstruct) src[index(cx - 8, cy + 85)] = 0x00ffffff;
        else src[index(cx - 8, cy + 85)] = 0xf9000000;
        auto clean = submit(src);
        if (active) {
          check(clean[index(cx, cy)] == 0xff000000, "tracking resumed");
          check(clean[index(cx, cy + 250)] == 0x00ff00ff && clean[index(260, cy - 100)] == 0x00112233,
                "detached HUD preserved");
        } else check(clean == src, "unchanged UI during cut, rate switch or collision");
        for (int k = 0; k < rate; k++) {
          auto got = show();
          check((got[3] & 1023) == (active ? 1u : 0u), "active count after reset");
          check(got[index(cx, cy + 250)] == bg[0], "no detached HUD duplication");
          if (!active) check(std::equal(got.begin() + 4, got.end(), bg.begin() + 4), "no stale markers after reset");
        }
      };
      batch(2, 400, 1, 0, false, false, false);
      batch(2, 400, 1, 0, false, false, false);
      batch(2, 400, 1, 0, false, true, false);
      batch(4, 416, 2, 0, false, true, false);
      batch(4, 408, 2, 0, false, true, false);
      batch(4, 412, 2, 0, false, true, false);
      batch(4, 428, 2, 0, false, false, true);
      batch(4, 432, 2, 1, true, false, false);
      batch(4, 434, 2, 1, true, false, false);
      batch(4, 438, 2, 1, false, false, false);
      batch(4, 440, 2, 1, false, true, false);
      batch(2, 446, 3, 1, false, true, false);
      batch(2, 448, 3, 1, false, true, false);
      batch(2, 450, 3, 1, false, true, false);
      batch(2, 454, 3, 2, false, false, false);
      // A 6x pan used to lose a complete diamond 26 pixels from the right edge.
      // Exercise both directions, including clipped tips and a lost inner tap.
      trial.Observe(4, 6, 2, false);
      int previous = 0;
      for (int inset : {48, 48, 48, 26, 10, 26, 10, 7}) {
        std::vector<uint32_t> edge(w * h, 0xff000000);
        put(edge, inset, cy);
        put(edge, w - 1 - inset, cy * 2);
        auto expected = edge;
        bool active = inset != 48 && inset != 7;
        if (active) std::fill(expected.begin(), expected.end(), 0xff000000);
        // Adjacent rows across the screen boundary must remain untouched.
        for (int x : {0, w - 1}) {
          int y = x ? cy - 1 : cy * 2 + 1;
          edge[index(x, y)] = expected[index(x, y)] = 0x00112233;
        }
        auto clean = submit(edge);
        if (inset != 48) check(clean == expected, "side clipping and neighboring scanlines");
        for (int k = 1; k <= 6; k++) {
          auto got = show();
          if (inset == 48) continue;
          check((got[3] & 1023) == (active ? 2u : 0u), "side marker count");
          int pos = inset + int(std::nearbyint(float(previous - inset) * (6 - k) / 6));
          for (int y : {cy, cy + 75}) {
            check((got[index(pos, y)] != bg[0]) == active, "left edge pan");
            check((got[index(w - 1 - pos, cy + y)] != bg[0]) == active, "right edge pan");
          }
        }
        previous = inset;
      }

      // Corel at heading 118: separated leaves, but the middle one used to
      // see two possible neighbours and hand all three back to FG.
      auto spread = [&](int a, int b, int c, int motion, bool active) {
        std::vector<uint32_t> markers(w * h, 0xff000000);
        for (int x : {a, b, c}) put(markers, x, cy);
        auto cleaned = submit(markers);
        if (active)
          check(std::all_of(cleaned.begin(), cleaned.end(), [](auto pixel) { return pixel == 0xff000000; }),
                "three separate leaves removed");
        else check(cleaned == markers, "unsafe convergence or new markers passed through");
        for (int k = 1; k <= 6; k++) {
          auto got = show();
          check((got[3] & 1023) == (active ? 3u : 0u), "three-leaf active count");
          if (!active) continue;
          int offset = int(std::nearbyint(float(motion) * (6 - k) / 6));
          for (int x : {a, b, c}) check(got[index(x + offset, cy + 75)] != bg[0], "three-leaf stem motion");
        }
      };
      spread(800, 908, 1022, 0, false);
      spread(800, 908, 1022, 0, true);
      spread(816, 924, 1038, -16, true);
      spread(1500, 1540, 1580, 0, false);
      spread(1480, 1540, 1600, 0, false);
      std::vector<uint32_t> src(w * h, 0xff000000);
      put(src, 700, cy);
      put(src, 736, cy);
      put(src, 2800, cy);
      check(Benchmark(gpu, ui.Get(), frame.Get(), src), "GPU timestamps");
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
