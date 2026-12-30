// A saved scene from a camera of choice (tests/room_view.hlsl): the probes and the bounce cache settle round it as in
// play, then what lights each pixel's surface is summed over the frames after, a picture a part
// (tools/rdc/room_view.py puts them together). SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "kRoomView.h"
#include "probes_test.hpp"

namespace ff7rt::probes_test {

namespace {

// --view-drift N: how far the bounced light wanders while nothing changes, over N stretches of kDriftFrames frames:
// that of each cell of the bounce cache, and that of the picture, by blocks of kBlock x kBlock pixels, as rays by the
// hundred from each pixel find it (what one ray errs by the denoiser takes out; what they all agree on it cannot).
constexpr uint32_t kDriftFrames = 32, kDriftRays = 4, kBlock = 16;
class Drift {
 public:
  Drift(size_t width, size_t height) : width_(width), across_(width / kBlock), down_(height / kBlock) {}

  void Cells(Context& ctx) {
    constexpr uint64_t kSlots = probes::kBounceSlots, kKeysAt = uint64_t{probes::kProbes} * probes::kStateBytes;
    Microsoft::WRL::ComPtr<ID3D12Resource> copy;
    copy.Attach(ctx.gpu.Uav(kSlots * 12));
    ctx.gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(copy.Get(), 0, probes::StateBuffer(), kKeysAt, kSlots * 4);
      list->CopyBufferRegion(copy.Get(), kSlots * 4, probes::StateBuffer(), kKeysAt + kSlots * 24, kSlots * 8);
    });
    const std::vector<uint32_t> words = ctx.gpu.ReadArray<uint32_t>(copy.Get(), kSlots * 3);
    if (cells_.empty()) cells_.resize(kSlots);
    ++looks_;
    for (uint64_t s = 0; s < kSlots; ++s) {
      const uint32_t x = words[kSlots + s * 2], y = words[kSlots + s * 2 + 1];
      Cell& c = cells_[s];
      if (words[s] == 0 || ((y >> 16) & 63u) == 0 || (c.n != 0 && c.key != words[s])) continue;
      const double l = 0.2126 * test::HalfToFloat(static_cast<uint16_t>(x)) +
                       0.7152 * test::HalfToFloat(static_cast<uint16_t>(x >> 16)) +
                       0.0722 * test::HalfToFloat(static_cast<uint16_t>(y));
      c.key = words[s];
      ++c.n;
      c.sum += l;
      c.squares += l * l;
    }
  }

  // How many of the cells are told, or find, that their light changes: the share of them since it was last asked.
  static void Alarms(const char* when) {
    probes::Health h;
    double cells = 0, told = 0, found = 0;
    while (probes::ReadHealth(&h)) cells += h.cells, told += h.told, found += h.found;
    if (cells > 0)
      std::printf("%s: %.2f%% of the cells told that their light changes, %.3f%% found it\n", when, 100 * told / cells,
                  100 * found / cells);
  }

  void Picture(const std::vector<float>& parts) {
    std::vector<double> blocks(across_ * down_, 0.0);
    for (size_t y = 0; y < down_ * kBlock; ++y)
      for (size_t x = 0; x < across_ * kBlock; ++x) {
        const float* const of = &parts[16 + (y * width_ + x) * 7 * 4];
        const float hits = std::max(of[7], 1.0f);
        for (int part : {3, 4})  // (the light that is not the day's, and the day's)
          blocks[y / kBlock * across_ + x / kBlock] +=
              (0.2126 * of[part * 4] + 0.7152 * of[part * 4 + 1] + 0.0722 * of[part * 4 + 2]) / hits /
              (kBlock * kBlock);
      }
    epochs_.push_back(std::move(blocks));
  }
  const std::vector<std::vector<double>>& epochs() const { return epochs_; }

  void Report(Context& ctx) {
    std::vector<double> of_cells, of_blocks;
    double light = 0, wanders = 0;
    for (const Cell& c : cells_) {
      if (c.n != looks_) continue;
      const double mean = c.sum / c.n, spread = std::sqrt(std::max(c.squares / c.n - mean * mean, 0.0));
      if (mean > 1e-3) of_cells.push_back(spread / mean);
      light += mean;
      wanders += spread;
    }
    const size_t n = epochs_.size();
    double whole = 0;
    for (size_t b = 0; b < across_ * down_; ++b) {
      double mean = 0, squares = 0;
      for (const auto& e : epochs_) mean += e[b] / static_cast<double>(n);
      for (const auto& e : epochs_) squares += (e[b] - mean) * (e[b] - mean) / static_cast<double>(n - 1);
      whole += mean / static_cast<double>(across_ * down_);
      if (mean > 1e-3) of_blocks.push_back(std::sqrt(squares) / mean);
    }
    Alarms("Drift");
    ctx.check(!of_cells.empty() && !of_blocks.empty(), "a scene's drift: no light");
    if (of_cells.empty() || of_blocks.empty()) return;
    const auto at = [](std::vector<double>& v, double share) {
      const size_t i = std::min(static_cast<size_t>(share * static_cast<double>(v.size())), v.size() - 1);
      std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(i), v.end());
      return 100 * v[i];
    };
    const double over =
        100.0 *
        static_cast<double>(std::count_if(of_blocks.begin(), of_blocks.end(), [](double v) { return v > 0.05; })) /
        static_cast<double>(of_blocks.size());
    std::printf("Drift: %zu cells, mean light %.2f nits, wander by %.1f%% (median), %.1f%% (90th), %.1f%% by light\n",
                of_cells.size(), light / static_cast<double>(of_cells.size()), at(of_cells, 0.5), at(of_cells, 0.9),
                100 * wanders / light);
    std::printf(
        "Drift: the picture's bounced light, %.3f nits, by %.2f%% (median), %.2f%% (90th), %.2f%% (99th), over "
        "5%% on %.1f%% of it\n",
        whole, at(of_blocks, 0.5), at(of_blocks, 0.9), at(of_blocks, 0.99), over);
  }

 private:
  struct Cell {
    uint32_t key = 0, n = 0;
    double sum = 0, squares = 0;
  };
  size_t width_, across_, down_;
  uint32_t looks_ = 0;
  std::vector<Cell> cells_;
  std::vector<std::vector<double>> epochs_;
};

// --view-change WHAT=TIMES: the light changes at once, and how much of the change is still to come in the picture's
// bounced light so many frames later, against what it settles at from empty cells (1: nothing has come; the median
// block and the whole picture). WHAT: `lamps`, marked as in play (lamp_marks.h); `hidden`, the lamps with no mark;
// `sun`.
template <class Stretch>
void RunChange(Context& ctx, Drift drift, const Stretch& stretch) {
  constexpr uint32_t kBefore = 1200, kEach = 8, kLong = 32, kSettled = 8;
  char what[16] = {};
  float times = 1;
  if (sscanf_s(ctx.view_change.c_str(), "%15[a-z]=%f", what, static_cast<unsigned>(sizeof(what)), &times) != 2) {
    ctx.check(false, "--view-change lamps, hidden or sun, =TIMES");
    return;
  }
  const std::string of = what;
  uint32_t f = 0;
  stretch(f, kBefore, 1, false, false);
  for (uint32_t i = 0; i < kSettled; ++i) drift.Picture(stretch(f, kLong, kDriftRays, false, true));
  Drift::Alarms("Change, before");
  if (of == "sun") {
    for (float& c : ctx.in.sun_color) c *= times;
  } else {
    std::vector<lamps::Lamp> given = ctx.day_lamps;
    for (lamps::Lamp& lamp : given) {
      for (float& c : lamp.color) c *= times;
      if (of == "lamps") lamp.marked |= FF7RT_LAMP_TELLS;
    }
    ctx.lamp_address = probes::UploadLamps(given.data(), ctx.lamp_count, true, nullptr, ctx.camera);
  }
  constexpr uint32_t kSteps[] = {8, 16, 32, 64, 128, 256, 512};
  uint32_t since = 0;
  for (const uint32_t step : kSteps) {  // (each picture of the kEach frames up to it)
    if (step - kEach > since) stretch(f, step - kEach - since, 1, false, false);
    drift.Picture(stretch(f, kEach, kDriftRays * 4, false, true));
    since = step;
    if (step == 32 || step == 128) Drift::Alarms(("Change, after " + std::to_string(step)).c_str());
  }
  probes::LightChanged();
  f = 0;
  stretch(f, kBefore, 1, false, false);
  for (uint32_t i = 0; i < kSettled; ++i) drift.Picture(stretch(f, kLong, kDriftRays, false, true));
  const auto& e = drift.epochs();
  const size_t blocks = e[0].size(), first = kSettled, last = kSettled + std::size(kSteps);
  std::vector<double> before(blocks, 0.0), after(blocks, 0.0);
  double was = 0, is = 0;
  for (size_t b = 0; b < blocks; ++b) {
    for (size_t i = 0; i < kSettled; ++i) before[b] += e[i][b] / kSettled, after[b] += e[last + i][b] / kSettled;
    was += before[b], is += after[b];
  }
  std::printf("Change, %s: %.3f nits to %.3f; still to come", ctx.view_change.c_str(),
              was / static_cast<double>(blocks), is / static_cast<double>(blocks));
  for (size_t i = first; i < last; ++i) {
    std::vector<double> left;
    double now = 0;
    for (size_t b = 0; b < blocks; ++b) {
      now += e[i][b];
      if (std::fabs(before[b] - after[b]) > 0.2 * after[b])
        left.push_back((e[i][b] - after[b]) / (before[b] - after[b]));
    }
    if (left.empty()) left.push_back(0);
    std::nth_element(left.begin(), left.begin() + static_cast<ptrdiff_t>(left.size() / 2), left.end());
    std::printf("%s after %u: %.2f (%.2f)", i == first ? "" : ",", kSteps[i - first], left[left.size() / 2],
                (now - is) / (was - is));
  }
  std::printf("\n");
}

void RunRoomView(Context& ctx, const std::string& view, size_t which) {
  using Microsoft::WRL::ComPtr;
  constexpr uint32_t kParts = 7, kWarm = 160;
  constexpr const char* kNames[kParts] = {"colour", "sun", "lamps", "rest", "day", "eye", "where"};
  float at[3] = {}, yaw = 0, pitch = 0, across = 0;  // cm; degrees
  uint32_t width = 836, height = 470, frames = 256;
  if (sscanf_s(view.c_str(), "%f,%f,%f,%f,%f,%f,%u,%u,%u", &at[0], &at[1], &at[2], &yaw, &pitch, &across, &width,
               &height, &frames) < 6 ||
      !(across > 1 && across < 170) || width == 0 || height == 0 || width > 3840 || height > 2160 || frames == 0) {
    ctx.check(false, "--view needs x,y,z,yaw,pitch,degrees across[,width,height[,frames]]");
    return;
  }
  ComPtr<ID3D12PipelineState> pass;
  pass.Attach(compute::MakePipeline(ctx.gpu.device, probes::RootSignature(), kRoomView, sizeof(kRoomView),
                                    "a scene's view", &ctx.error));
  // The camera's axes as the game has them: x ahead, y to the right, z up.
  constexpr float kDegree = 3.14159265f / 180;
  const float cy = std::cos(yaw * kDegree), sy = std::sin(yaw * kDegree), cp = std::cos(pitch * kDegree),
              sp = std::sin(pitch * kDegree), wide = std::tan(across * kDegree / 2),
              high = wide * static_cast<float>(height) / static_cast<float>(width);
  std::vector<float> start(16 + size_t{width} * height * kParts * 4, 0.0f);
  const float head[16] = {at[0],      at[1],     at[2], 0, cp * cy,         cp * sy,         sp,        0,
                          -sy * wide, cy * wide, 0,     0, -sp * cy * high, -sp * sy * high, cp * high, 0};
  std::copy(std::begin(head), std::end(head), start.begin());
  ComPtr<ID3D12Resource> first, out;
  first.Attach(ctx.gpu.Upload(start));
  out.Attach(ctx.gpu.Uav(start.size() * 4));
  if (!pass || !first || !out) {
    ctx.check(false, "a scene's view: " + ctx.error);
    return;
  }
  probes::SetBounceCache(true, true);
  // One frame of play, its number `f`: the probes, the cells (unless `held`; `anew`: from none) and `times` rays a
  // pixel into the sums. They are emptied before it where a stretch `begins`, and can be read after it where one
  // `ends`.
  const auto frame = [&](uint32_t f, bool begins, bool ends, uint32_t times, bool held, bool anew) {
    ctx.update(f < 16 ? ctx.every : ctx.game_schedule, 1, at);
    ctx.gpu.Run([&](ID3D12GraphicsCommandList* list) {
      if (begins) {
        compute::Transition(list, out.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyBufferRegion(out.Get(), 0, first.Get(), 0, start.size() * 4);
        compute::Transition(list, out.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      }
      list->SetDescriptorHeaps(1, &ctx.scene.heap);
      gi::LightInputs in = ctx.in;
      in.frame = 100 + f;
      probes::RecordBegin(list);
      if (!held) probes::RecordBounceCache(list, in, anew);
      in.out_pitch = width | height << 16;
      for (uint32_t i = 0; i < times; ++i) {
        in.frame = (100 + f) * times + i;  // (rays of its own)
        probes::RecordWithProbes(list, in, pass.Get(), 0, out->GetGPUVirtualAddress(), (width + 7) / 8,
                                 (height + 7) / 8);
        compute::UavBarrier(list);
      }
      probes::RecordEnd(list);
      if (ends)
        compute::Transition(list, out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    });
  };
  // So many frames, the sums then those of the last of them alone where they are read (`read`).
  const auto stretch = [&](uint32_t& f, uint32_t count, uint32_t times, bool held, bool read) {
    for (uint32_t i = 0; i < count; ++i, ++f) frame(f, i == 0, i + 1 == count, times, held, f == 0);
    return read ? ctx.gpu.ReadArray<float>(out.Get(), start.size()) : std::vector<float>{};
  };
  if (!ctx.view_change.empty()) {
    RunChange(ctx, Drift(width, height), stretch);
    return;
  }
  uint32_t f = 0;
  stretch(f, kWarm, 1, false, false);
  if (ctx.view_drift != 0) {
    Drift drift(width, height);
    for (uint32_t i = 0; i < (ctx.view_drift & 0xFFFFu); ++i) {
      drift.Cells(ctx);
      drift.Picture(stretch(f, kDriftFrames, kDriftRays, ctx.view_drift >> 16 != 0, true));
    }
    return drift.Report(ctx);
  }
  const std::vector<float> sums = stretch(f, frames, 1, false, true);
  if (sums.size() != start.size()) {
    ctx.check(false, "a scene's view: readback");
    return;
  }
  size_t met = 0;
  std::vector<float> image(size_t{width} * height * 3);
  for (uint32_t part = 0; part < kParts; ++part) {
    for (size_t p = 0; p < size_t{width} * height; ++p) {
      const float* const of = &sums[16 + p * kParts * 4];
      const float hits = std::max(of[7], 1.0f);
      met += part == 0 && of[7] > 0;
      for (size_t c = 0; c < 3; ++c) image[p * 3 + c] = of[part * 4 + c] / hits;
    }
    if (!ctx.images.empty())
      WritePfm(ctx.images + "_view" + std::to_string(which) + "_" + kNames[part] + ".pfm", width, height, image);
  }
  std::printf("The scene from %.0f %.0f %.0f, %.1f degrees round and %.1f up, %.1f across: %zu of %zu pixels on it\n",
              at[0], at[1], at[2], yaw, pitch, across, met, size_t{width} * height);
  ctx.check(met > size_t{width} * height / 2, "a scene's view: next to nothing in it");
}

}  // namespace

void RunRoomViews(Context& ctx, const std::vector<std::string>& views) {
  std::printf("The game's camera stood at %.0f %.0f %.0f\n", ctx.camera[0], ctx.camera[1], ctx.camera[2]);
  for (size_t i = 0; i < views.size(); ++i) RunRoomView(ctx, views[i], i);
}

}  // namespace ff7rt::probes_test
