// What the tests of the player's lighting measure (probes_player_test.cpp, probes_player_direct_test.cpp): the GPU's
// time for a frame's steps, and how far a pixel's light strays from frame to frame, by what is lit.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

#include "probes_test.hpp"

namespace ff7rt::probes_test {

// --player-profile times the same dispatches on the same loaded materials. The first frames are left out, the marks
// read back once after all of them, and the median of eight 12-frame means is reported. This is for comparing kernels:
// PresentMon in the running game measures frame times.
class Timings {
 public:
  static constexpr uint32_t kWarm = 32, kWindows = 8, kFrames = 12;
  static constexpr uint32_t kCount = kWindows * kFrames;

  // `steps`: a frame's, each between two marks.
  bool Init(Context& ctx, std::vector<const char*> steps) {
    steps_ = std::move(steps);
    marks_ = static_cast<uint32_t>(steps_.size()) + 1;
    queries_ = kCount * marks_;
    const D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, queries_, 0};
    data_.Attach(ctx.gpu.Uav(queries_ * sizeof(uint64_t)));
    return data_ && SUCCEEDED(ctx.gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap_))) &&
           SUCCEEDED(ctx.gpu.queue()->GetTimestampFrequency(&ticks_)) && ticks_;
  }

  // A frame's first mark, in its list; the others follow it there.
  void Begin(ID3D12GraphicsCommandList* list) {
    list_ = list;
    Mark();
  }
  void Mark() {
    list_->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, at_++);
    if (at_ == queries_) list_->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, queries_, data_.Get(), 0);
  }
  static void Extra(void* t) { static_cast<Timings*>(t)->Mark(); }

  // Each step's ms, then their sum's; none when a frame is missing.
  using Windows = std::array<double, kWindows>;

  static double Median(Windows v) {
    std::sort(v.begin(), v.end());
    return (v[kWindows / 2 - 1] + v[kWindows / 2]) * .5;
  }

  // Each step's mean ms in every window, the whole's last; none where the queries did not all come in.
  std::vector<Windows> StepWindows(Context& ctx) const {
    if (at_ != queries_) return {};
    const auto raw = ctx.gpu.ReadArray<uint64_t>(data_.Get(), queries_);
    if (raw.size() < queries_ || !std::is_sorted(raw.begin(), raw.end())) return {};
    const auto step = [&](uint32_t begin, uint32_t end) {
      Windows ms = {};
      for (uint32_t f = 0; f < kCount; ++f)
        ms[f / kFrames] += double(raw[f * marks_ + end] - raw[f * marks_ + begin]) * 1000.0 / double(ticks_) / kFrames;
      return ms;
    };
    std::vector<Windows> all;
    for (uint32_t i = 0; i + 1 < marks_; ++i) all.push_back(step(i, i + 1));
    all.push_back(step(0, marks_ - 1));
    return all;
  }

  // The windows' medians.
  std::vector<double> Steps(Context& ctx) const {
    std::vector<double> all;
    for (const Windows& step : StepWindows(ctx)) all.push_back(Median(step));
    return all;
  }

  bool Report(Context& ctx, bool path, bool high) const {
    return Report(ctx, path ? (high ? "PT Quality" : "PT Performance") : (high ? "RT Quality" : "RT Performance"));
  }
  bool Report(Context& ctx, const char* what) const {
    const std::vector<double> ms = Steps(ctx);
    if (ms.empty()) return false;
    std::printf("Player timing %s", what);
    for (size_t i = 0; i < steps_.size(); ++i) std::printf(" %s %.4f", steps_[i], ms[i]);
    if (steps_.size() > 1) std::printf(" total %.4f", ms.back());
    std::printf(" ms\n");
    return true;
  }

 private:
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_;
  Microsoft::WRL::ComPtr<ID3D12Resource> data_;
  ID3D12GraphicsCommandList* list_ = nullptr;
  std::vector<const char*> steps_;
  uint64_t ticks_ = 0;
  uint32_t marks_ = 0, queries_ = 0, at_ = 0;
};

// What a pixel shows: skin, eyes and hair by the game's shading model, other strands and fur by our marks
// (scene_fit.hpp), so are bright surfaces of anything, white cloth above all, and the rest.
enum Kind : uint8_t { kRest, kSkin, kEyes, kHair, kStrands, kBright, kKinds };
inline bool OfBody(uint8_t kind) {
  return kind != kRest && kind != kBright;
}

// How far a pixel's light strays from its own mean from frame to frame, and how far the mean of 8x8 pixels of a kind
// does (what Ray Reconstruction is left with once the grain is blurred), before it has seen any of it: as shares of the
// kind's mean light. The same of the means of kRun frames in a row, as it gathers them: noise that stays from frame to
// frame, a reservoir's, hardly shrinks there. The view and the scene stand still.
class KindNoise {
 public:
  KindNoise(const std::vector<uint8_t>& kinds, uint32_t width, uint32_t height)
      : kinds_(kinds), width_(width), height_(height), pixels_(kinds.size()), blocks_(Blocks() * kKinds) {}

  // A frame's light, a pixel each.
  void Add(const std::vector<float>& light) {
    std::vector<double> sums(blocks_.size());
    std::vector<uint32_t> counts(blocks_.size());
    for (uint32_t y = 0; y < height_; ++y)
      for (uint32_t x = 0; x < width_; ++x) {
        const size_t p = size_t{y} * width_ + x;
        const size_t b = (size_t{y / kBlock} * ((width_ + kBlock - 1) / kBlock) + x / kBlock) * kKinds + kinds_[p];
        pixels_[p].Add(light[p], frames_);
        sums[b] += light[p];
        ++counts[b];
      }
    for (size_t b = 0; b < blocks_.size(); ++b)
      if (counts[b] >= kBlock * kBlock / 2) blocks_[b].Add(sums[b] / counts[b], frames_);
    ++frames_;
  }

  // A kind's mean light, and how far a pixel and 8x8 of them stray from theirs, in a frame and in the mean of kRun.
  struct Strays {
    size_t pixels = 0;
    double mean = 0, pixel = 0, block = 0, run_pixel = 0, run_block = 0;
  };
  Strays Of(int kind) const {
    Strays s;
    double grain = 0, blotch = 0, run_grain = 0, run_blotch = 0;
    size_t m = 0;
    for (size_t p = 0; p < pixels_.size(); ++p) {
      if (kinds_[p] != kind) continue;
      s.mean += pixels_[p].sum / frames_;
      grain += pixels_[p].Variance(frames_);
      run_grain += pixels_[p].RunVariance(frames_);
      ++s.pixels;
    }
    for (size_t b = kind; b < blocks_.size(); b += kKinds) {
      if (blocks_[b].squares == 0) continue;
      blotch += blocks_[b].Variance(frames_);
      run_blotch += blocks_[b].RunVariance(frames_);
      ++m;
    }
    if (s.pixels == 0 || !(s.mean > 0)) return s;
    const double each = m != 0 ? 1.0 / m : 0.0;
    s.mean /= static_cast<double>(s.pixels);
    s.pixel = std::sqrt(grain / s.pixels) / s.mean;
    s.block = std::sqrt(blotch * each) / s.mean;
    s.run_pixel = std::sqrt(run_grain / s.pixels) / s.mean;
    s.run_block = std::sqrt(run_blotch * each) / s.mean;
    return s;
  }

  void Report(const char* what) const {
    static constexpr const char* kNames[kKinds] = {"the rest", "skin", "eyes", "hair", "strands and fur", "bright"};
    std::printf("Player light %s:", what);
    for (int k = 0; k < kKinds; ++k) {
      const Strays s = Of(k);
      if (s.pixels < 64 || !(s.mean > 0)) continue;
      std::printf(" %s %.4f (a pixel strays %.4f, 8x8 %.4f; over %u frames %.4f, %.4f);", kNames[k], s.mean, s.pixel,
                  s.block, kRun, s.run_pixel, s.run_block);
    }
    std::printf("\n");
  }

 private:
  static constexpr uint32_t kBlock = 8, kRun = 8;
  struct Sum {
    double sum = 0, squares = 0, run = 0, runs = 0, run_squares = 0;
    void Add(double v, uint32_t frame) {
      sum += v;
      squares += v * v;
      run += v / kRun;
      if (frame % kRun != kRun - 1) return;
      runs += run;
      run_squares += run * run;
      run = 0;
    }
    static double Of(double sum, double squares, uint32_t n) {
      return n > 1 ? std::max(0.0, (squares - sum * sum / n) / (n - 1)) : 0.0;
    }
    double Variance(uint32_t n) const { return Of(sum, squares, n); }
    double RunVariance(uint32_t n) const { return Of(runs, run_squares, n / kRun); }
  };
  size_t Blocks() const { return size_t{(width_ + kBlock - 1) / kBlock} * ((height_ + kBlock - 1) / kBlock); }

  const std::vector<uint8_t>& kinds_;
  uint32_t width_, height_, frames_ = 0;
  std::vector<Sum> pixels_, blocks_;
};

// The view's marks with the game's base colour, from the composite's bindings (the marks of MarkView have none).
void MarkBright(Context& ctx);
std::vector<uint8_t> MarkCutView(Context& ctx);

// Path tracing's direct light on the frame, as the add-on records it at the game's composite (`kinds`: Kind a pixel):
// its time, how far it strays (with --images its mean as a picture), or that it is light and as bright in a cut's first
// frame as later on (tests/probes_player_direct_test.cpp).
void RunPlayerDirect(Context& ctx, const std::vector<uint8_t>& kinds, bool profile, bool noise);

// The bounced light over `frames` frames, `slot` its output among SampleGI's, against what it stands for: the cells of
// what moves against rays of each hit's own, two pixels' shared ray against one each
// (tests/probes_player_arms_test.cpp).
void CheckOwnRays(Context& ctx, size_t slot, const std::vector<uint8_t>& kinds, uint32_t frames);
// The same by the code of ctx.variants (tools/shader_variants.py): each one's light against the variant "reference" or
// the build's own; and their times, by turns.
void CompareVariants(Context& ctx, size_t slot, const std::vector<uint8_t>& kinds, uint32_t frames);
void TimeVariants(Context& ctx);

}  // namespace ff7rt::probes_test
