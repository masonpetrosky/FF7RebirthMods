// What the tests of cut-out draws share (tests/prop_masks_test.cpp, tests/strands_test.cpp): the CPU's reading of a
// mask as the add-on copies it, short rays across a draw's triangles where that mask is clear about them, and frames
// that draw the draws as the game does and trace such rays in their scene. SPDX-License-Identifier: MIT

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "geometry/draws.hpp"
#include "gpu.hpp"
#include "ray_passes.hpp"
#include "textures.hpp"

namespace ff7rt::test {

inline float HalfOf(uint32_t bits) {
  const uint32_t sign = bits >> 15 & 1, exponent = bits >> 10 & 31, fraction = bits & 1023;
  const float value =
      exponent == 0 ? std::ldexp(float(fraction), -24) : std::ldexp(float(1024 + fraction), int(exponent) - 25);
  return sign != 0 ? -value : value;
}

// A BC4 mask on the add-on's grid (draw_geometry.hlsl, CopyMask): its red, bilinear at each cell's centre.
class MaskGrid {
 public:
  MaskGrid(const std::vector<uint8_t>& blocks, uint32_t width, uint32_t height) : red_(size_t{kGrid} * kGrid) {
    std::vector<float> texels(size_t{width} * height);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) texels[size_t{y} * width + x] = Bc4Texel(blocks, width, x, y);
    const auto texel = [&](int x, int y) {
      const auto wrap = [](int i, uint32_t n) { return static_cast<size_t>((i % int(n) + int(n)) % int(n)); };
      return double(texels[wrap(y, height) * width + wrap(x, width)]);
    };
    for (int cy = 0; cy < kGrid; ++cy)
      for (int cx = 0; cx < kGrid; ++cx) {
        const double x = (cx + 0.5) / kGrid * width - 0.5, y = (cy + 0.5) / kGrid * height - 0.5;
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const double fx = x - x0, fy = y - y0;
        red_[size_t(cy) * kGrid + size_t(cx)] =
            static_cast<float>((texel(x0, y0) * (1 - fx) + texel(x0 + 1, y0) * fx) * (1 - fy) +
                               (texel(x0, y0 + 1) * (1 - fx) + texel(x0 + 1, y0 + 1) * fx) * fy);
      }
  }
  // Whether it keeps the cell at (u, v) and every cell round it (1), none of them (0), or some (-1: an edge).
  int At(double u, double v) const {
    const int cx = int(std::floor((u - std::floor(u)) * kGrid)), cy = int(std::floor((v - std::floor(v)) * kGrid));
    int keeps = 0;
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {
        const float red =
            red_[size_t((cy + dy + kGrid) % kGrid) * kGrid + size_t((cx + dx + kGrid) % kGrid)];  // it repeats
        if (std::abs(red - 0.5f) < 0.03f) return -1;
        keeps += red >= 0.5f;
      }
    return keeps == 9 ? 1 : keeps == 0 ? 0 : -1;
  }

 private:
  static constexpr int kGrid = draws::kMaskGrid;
  std::vector<float> red_;
};

// Rays that cross triangles where what cuts them out is clear about it.
struct CrossingRays {
  std::vector<float> rays;    // origin, 0, direction, length
  std::vector<uint8_t> kept;  // whether the point is kept
  // A ray from `ahead` cm before the triangle at p[0] + u e1 + v e2 to as far behind it. False for a triangle too small
  // to tell its sides apart.
  bool Add(const std::array<Vec3, 3>& p, double u, double v, double ahead, bool keeps) {
    Vec3 e1, e2;
    for (int a = 0; a < 3; ++a) e1[a] = p[1][a] - p[0][a], e2[a] = p[2][a] - p[0][a];
    Vec3 n = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const double area2 = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (area2 < 25 * ahead * ahead) return false;
    for (int a = 0; a < 3; ++a) rays.push_back(float(p[0][a] + e1[a] * u + e2[a] * v + n[a] / area2 * ahead));
    rays.push_back(0);
    for (int a = 0; a < 3; ++a) rays.push_back(float(-n[a] / area2));
    rays.push_back(float(2 * ahead));
    kept.push_back(keeps);
    return true;
  }
};
// Where on each triangle: the weights of its second and third corner.
constexpr double kCrossAt[4][2] = {{1 / 3.0, 1 / 3.0}, {0.12, 0.2}, {0.6, 0.15}, {0.2, 0.65}};

// A draw's triangle in translated world (its first instance), a character's in its bones' pose.
inline std::array<Vec3, 3> TriangleOf(const FakeDraws& fake, const FakeDraw& d, uint32_t t) {
  const std::array<double, 16> m = LocalToWorld(d, fake.scene);
  const Vec3 pre_view = {fake.view[312], fake.view[313], fake.view[314]};
  std::array<Vec3, 3> p;
  for (uint32_t k = 0; k < 3; ++k) p[k] = Translate(Local(d, 3 * t + k, d.bones), m, pre_view);
  return p;
}

// Frames as the game draws them: the draws in a list of their own, then the view's scene at a light's draw in the next.
class DrawFrames {
 public:
  DrawFrames(Gpu& gpu, Checks& check, FakeDraws& fake, capture::Manager& manager)
      : gpu_(gpu), check_(check), fake_(fake), manager_(manager), view_(fake.view.size() * 4) {
    memcpy(view_.data(), fake.view.data(), view_.size());
  }

  // `closed_only`: the same draws first in a list that is closed and never submitted, as if it came after the batch.
  void Run(const std::vector<capture::DrawRecord>& records, bool closed_only = false,
           const std::function<void(ID3D12GraphicsCommandList*, const capture::Manager::SceneView&)>& at_light = {}) {
    const uint64_t key = FakeViewKey(view_, frame_);
    for (int pass = closed_only ? 0 : 1; pass < 2; ++pass) {
      ID3D12CommandAllocator* allocator = nullptr;
      ID3D12GraphicsCommandList* list = nullptr;
      gpu_.NewList(&allocator, &list);
      list->SetDescriptorHeaps(1, &fake_.heap);
      capture::ListWork work;
      for (capture::DrawRecord r : records) {
        r.view_frame = frame_;
        r.view_key = key;
        manager_.AtDraw(&work, r);
      }
      manager_.AtClose(list, &work);
      list->Close();
      if (pass == 0) {
        manager_.AtReset(&work);
      } else {
        manager_.AtExecute(gpu_.queue(), &work);
        ID3D12CommandList* lists[] = {list};
        gpu_.queue()->ExecuteCommandLists(1, lists);
        gpu_.WaitIdle();
      }
      list->Release();
      allocator->Release();
    }
    gpu_.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &fake_.heap);
      capture::ListWork work;
      capture::Manager::SceneView scene;
      std::string why;
      const bool built = manager_.AtLightDraw(list, &work, fake_.view_buf->GetGPUVirtualAddress(), key, &scene, &why,
                                              capture::Manager::kSunPass, fake_.heap);
      check_(built, "frame " + std::to_string(frame_) + " has no scene: " + why);
      if (built && at_light) at_light(list, scene);
      manager_.AtPassDone(list, &work);
      manager_.AtClose(list, &work);
      manager_.AtExecute(gpu_.queue(), &work);
    });
    manager_.AtPresent();
    gpu_.WaitIdle();
    ++frame_;
  }

  // One frame, and in its scene the rays: how many a hole let through and how many a kept point stopped, of how many.
  struct Seen {
    uint32_t kept = 0, stopped = 0, holes = 0, passed = 0;
    std::string Text() const {
      return std::to_string(stopped) + " of " + std::to_string(kept) + " rays at kept points stopped, " +
             std::to_string(passed) + " of " + std::to_string(holes) + " through the holes";
    }
    // Every kept point stops its ray, and the holes let theirs through but for the odd one with another layer of the
    // same right behind.
    bool Right(uint32_t least_percent = 98) const {
      return stopped == kept && kept != 0 && passed * 100 >= holes * least_percent;
    }
  };
  Seen Trace(const std::vector<capture::DrawRecord>& records, const CrossingRays& rays,
             uint32_t asks = draws::kAllInstances) {
    const uint32_t count = static_cast<uint32_t>(rays.kept.size());
    ID3D12Resource* const in = gpu_.Upload(rays.rays);
    ID3D12Resource* const out = gpu_.Uav(size_t{count} * 16);
    Run(records, false, [&](ID3D12GraphicsCommandList* list, const capture::Manager::SceneView& scene) {
      const CutOutScene cut = {scene.tlas,
                               scene.records,
                               scene.uv_soup,
                               scene.masks,
                               {scene.alpha_limits[0], scene.alpha_limits[1], scene.alpha_limits[2]}};
      RecordCutOutRays(list, cut, in->GetGPUVirtualAddress(), count, out->GetGPUVirtualAddress(), asks);
    });
    const std::vector<float> hits = gpu_.ReadArray<float>(out, size_t{count} * 4);
    Seen seen;
    for (uint32_t i = 0; i < count; ++i) {
      const bool hit = hits[4 * size_t{i}] >= 0;
      seen.kept += rays.kept[i] != 0;
      seen.stopped += rays.kept[i] != 0 && hit;
      seen.holes += rays.kept[i] == 0;
      seen.passed += rays.kept[i] == 0 && !hit;
    }
    in->Release();
    out->Release();
    return seen;
  }

 private:
  Gpu& gpu_;
  Checks& check_;
  FakeDraws& fake_;
  capture::Manager& manager_;
  std::vector<uint8_t> view_;
  uint32_t frame_ = 1;
};

}  // namespace ff7rt::test
