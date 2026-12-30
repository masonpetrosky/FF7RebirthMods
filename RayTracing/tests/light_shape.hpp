// The shape of the light round a probe (src/lighting/light_shape.hlsli) against brute force: a bright round spot over
// an even light, a sky over a ground and the two together, seen through the lobes of rough surfaces and off strands of
// hair. SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "kLightShape.h"

namespace ff7rt::test {

namespace light_shape {

struct V {
  double x = 0, y = 0, z = 0;
};
inline V operator+(V a, V b) {
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline V operator*(V a, double k) {
  return {a.x * k, a.y * k, a.z * k};
}
inline double Dot(V a, V b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline V Cross(V a, V b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline V Unit(V a) {
  return a * (1 / std::sqrt(std::max(Dot(a, a), 1e-30)));
}

// `share` of `nits` in a spot exp(k (cos - 1)) round `at`, the rest even; and a sky of `sky` nits over a ground of a
// share of it.
struct Light {
  V at, up;
  double k = 1, share = 0, nits = 1, sky = 0, ground = 0;
  double operator()(V d) const {
    const double spot = 2 * k / (1 - std::exp(-2 * k)) * std::exp(k * (Dot(at, d) - 1));
    return nits * (1 - share + share * spot) + (Dot(up, d) > 0 ? sky : sky * ground);
  }
  double Mean() const { return nits + 0.5 * sky * (1 + ground); }
};

constexpr double kPi = 3.14159265358979;
constexpr double kGolden = 0.6180339887498949;

inline double Lambda(double c, double a) {
  return (std::sqrt(1 + a * a * (1 - c * c) / std::max(c * c, 1e-8)) - 1) / 2;
}

// GGX's reflection of `light` at roughness `r` (its F0 0.04) to `v`, over what it reflects of an even one: the visible
// normals' sampling (src/lighting/ggx.hlsli).
inline double Through(const Light& light, V n, V v, double r) {
  const double a = r * r, nov = std::max(Dot(n, v), 1e-4);
  const V t = Unit(Cross(std::fabs(n.z) < 0.9 ? V{0, 0, 1} : V{1, 0, 0}, n)), b = Cross(n, t);
  const V vh = Unit({a * Dot(v, t), a * Dot(v, b), nov});
  const double len = std::sqrt(vh.x * vh.x + vh.y * vh.y);
  const V t1 = len > 1e-9 ? V{-vh.y / len, vh.x / len, 0} : V{1, 0, 0}, t2 = Cross(vh, t1);
  double sum = 0, weights = 0;
  constexpr int kRays = 3000;
  for (int i = 0; i < kRays; ++i) {
    const double rho = std::sqrt((i + 0.5) / kRays), phi = 2 * kPi * std::fmod(i * kGolden, 1.0);
    const double p1 = rho * std::cos(phi), s = 0.5 * (1 + vh.z);
    const double p2 = (1 - s) * std::sqrt(std::max(0.0, 1 - p1 * p1)) + s * rho * std::sin(phi);
    const V nh = t1 * p1 + t2 * p2 + vh * std::sqrt(std::max(0.0, 1 - p1 * p1 - p2 * p2));
    const V hl = Unit({a * nh.x, a * nh.y, std::max(nh.z, 1e-6)});
    const V h = t * hl.x + b * hl.y + n * hl.z;
    const V l = h * (2 * Dot(v, h)) + v * -1;
    const double nol = Dot(n, l);
    if (nol <= 0) continue;
    const double lv = Lambda(nov, a), ll = Lambda(nol, a);
    const double w = (0.04 + 0.96 * std::pow(1 - std::clamp(Dot(v, h), 0.0, 1.0), 5)) * (1 + lv) / (1 + lv + ll);
    sum += w * light(l);
    weights += w;
  }
  return sum / weights;
}

// What a strand along `t` reflects of it to `v`: from a cone round itself, blurred along it as the shader has it (a
// lobe of k 24), even round it on the side that `out` leads to.
inline double OffStrand(const Light& light, V t, V v, V out) {
  const V n = Unit(v + t * -Dot(t, v)), b = Cross(t, n);
  double sum = 0, weights = 0;
  constexpr int kRays = 3000;
  for (int i = 0; i < kRays; ++i) {
    const double phi = 2 * kPi * (i + 0.5) / kRays;
    const double u = std::sqrt(-2 * std::log(std::max(std::fmod(i * 0.7548776662466927, 1.0), 1e-9))) *
                     std::cos(2 * kPi * std::fmod(i * 0.5698402910980532, 1.0));
    const double angle = std::asin(std::clamp(-Dot(t, v), -1.0, 1.0)) + u / std::sqrt(24.0);
    const V d = t * std::sin(angle) + (n * std::cos(phi) + b * std::sin(phi)) * std::cos(angle);
    if (Dot(d, out) <= 0) continue;
    sum += light(d);
    weights += 1;
  }
  return weights > 60 ? sum / weights : -1;  // (-1: none of the cone is outside the head)
}

}  // namespace light_shape

inline void CheckLightShape(Gpu& gpu, Checks& check) {
  using namespace light_shape;
  using Microsoft::WRL::ComPtr;
  struct Query {
    float texels[36][4], other[36][4];
    float normal[3], roughness, view[3], between;
    float strand[4], out[4];
  };
  static_assert(sizeof(Query) == 36 * 32 + 64);
  constexpr size_t kAnswers = 10, kQueries = 300;
  std::mt19937 random(5);
  std::uniform_real_distribution<double> uniform(0, 1);
  std::normal_distribution<double> normal;
  const auto anywhere = [&] { return Unit({normal(random), normal(random), normal(random)}); };
  // The texels' directions (octahedron.hlsli), and the sphere's points.
  V texels[36];
  for (int i = 0; i < 36; ++i) {
    const double x = (i % 6 + 0.5) / 3 - 1, y = (i / 6 + 0.5) / 3 - 1, z = 1 - std::fabs(x) - std::fabs(y);
    const double fold = std::max(-z, 0.0);
    texels[i] = Unit({x + (x >= 0 ? -fold : fold), y + (y >= 0 ? -fold : fold), z});
  }
  std::vector<V> sphere(6000);
  for (size_t i = 0; i < sphere.size(); ++i) {
    const double z = 1 - (2 * static_cast<double>(i) + 1) / static_cast<double>(sphere.size());
    const double phi = 2 * kPi * std::fmod(static_cast<double>(i) * kGolden, 1.0), s = std::sqrt(1 - z * z);
    sphere[i] = {s * std::cos(phi), s * std::sin(phi), z};
  }
  const auto fall = [&](const Light& light, float (*to)[4], int channel) {
    double sums[36] = {};
    for (const V& d : sphere) {
      const double nits = light(d);
      for (int t = 0; t < 36; ++t) sums[t] += nits * std::max(Dot(d, texels[t]), 0.0);
    }
    for (int t = 0; t < 36; ++t) to[t][channel] = static_cast<float>(sums[t] * 4 / static_cast<double>(sphere.size()));
  };
  struct Case {
    Light lights[4];
    V n, v, t, out;
    double roughness = 0;
  };
  std::vector<Case> cases(kQueries);
  std::vector<Query> queries(kQueries);
  for (size_t i = 0; i < kQueries; ++i) {
    Case& c = cases[i];
    Query& q = queries[i];
    c.n = anywhere();
    do c.v = anywhere();
    while (Dot(c.v, c.n) < 0.1);
    c.roughness = 0.38 + 0.42 * uniform(random);
    do c.t = anywhere();
    while (std::fabs(Dot(c.t, c.v)) > 0.9);
    c.out = anywhere();
    c.out = Unit(c.out + c.t * (-Dot(c.out, c.t) * (0.5 + 0.5 * uniform(random))));
    if (Dot(c.out, c.v) < 0) c.out = c.out * -1;
    for (int k = 0; k < 4; ++k) {
      Light& light = c.lights[k];
      light.at = anywhere();
      light.k = std::exp(0.7 + 5 * uniform(random));  // 2 to 300: from a bright side to a far window
      light.share = i < 4 ? 0 : 0.1 + 0.85 * uniform(random);
      light.nits = std::exp(-3 + 9 * uniform(random));
      light.up = anywhere();
      if (i >= 4 && k >= 2) {  // a sky, and in the last channel a spot in it too
        light.sky = light.nits;
        light.ground = 0.02 + 0.58 * uniform(random);
        light.nits *= k == 2 ? 0 : 0.1 + 0.9 * uniform(random);
      }
      fall(light, q.texels, k);
      // The next probe sees the same spot 25 degrees off, half as much light all in all.
      Light moved = light;
      moved.at = Unit(light.at + Unit(Cross(light.at, anywhere())) * std::tan(25 * kPi / 180));
      moved.nits = 0.5 * light.nits;
      fall(moved, q.other, k);
    }
    const auto put = [](float* to, V from) {
      to[0] = static_cast<float>(from.x);
      to[1] = static_cast<float>(from.y);
      to[2] = static_cast<float>(from.z);
    };
    put(q.normal, c.n);
    put(q.view, c.v);
    put(q.strand, c.t);
    put(q.out, c.out);
    q.roughness = static_cast<float>(c.roughness);
    q.between = 0.5f;
  }
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRoot(gpu.device, 1, 1, 0, "the light's shape", &error));
  ComPtr<ID3D12PipelineState> pso;
  pso.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kLightShape, sizeof(kLightShape), "the light's shape", &error));
  ComPtr<ID3D12Resource> asked, out;
  asked.Attach(gpu.Upload(queries));
  out.Attach(gpu.Uav(kQueries * kAnswers * 16));
  if (!root || !pso || !asked || !out) {
    check(false, "the light's shape: " + error);
    return;
  }
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetComputeRootSignature(root.Get());
    list->SetPipelineState(pso.Get());
    list->SetComputeRootShaderResourceView(0, asked->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
    list->Dispatch(static_cast<UINT>(kQueries), 1, 1);
  });
  const auto answers = gpu.ReadArray<float>(out.Get(), kQueries * kAnswers * 4);
  if (answers.size() != kQueries * kAnswers * 4) {
    check(false, "the light's shape: readback");
    return;
  }
  const auto got = [&](size_t i, size_t which, int k) { return double{answers[(i * kAnswers + which) * 4 + k]}; };
  // An even light is itself, whatever it is seen through.
  double uneven = 0;
  for (size_t i = 0; i < 4; ++i)
    for (int k = 0; k < 4; ++k)
      for (const size_t which : {0, 3, 4, 5, 7}) {
        const double right = cases[i].lights[k].nits * (which == 7 ? 0.7286 : 1);  // (half way, by the square roots)
        uneven = std::max(uneven, std::fabs(got(i, which, k) / right - 1));
      }
  std::printf("The light's shape, an even light: %.2f%% off at the most\n", 100 * uneven);
  check(uneven < 0.02, "an even light is not itself through a lobe or off a strand");
  // A normal that leans away from the camera is bent back to be square to the view and no further: seen from behind,
  // it keeps all of itself but its part along the view. One that faces the camera stays.
  size_t turned = 0;
  for (size_t i = 0; i < kQueries; ++i) {
    const V seen = {got(i, 8, 0), got(i, 8, 1), got(i, 8, 2)};
    const double nov = Dot(cases[i].n, cases[i].v), across = std::sqrt(std::max(1 - nov * nov, 0.0));
    if (Dot(seen, cases[i].v) > -0.01 || got(i, 8, 3) < 0.9999) ++turned;
    if (across > 0.3 && (Dot(seen, cases[i].v) < -0.07 || Dot(seen, cases[i].n) < across - 0.07)) ++turned;
  }
  check(turned == 0, "a normal is not itself as the camera sees it");
  // The errors in stops, and those of the light over the half sphere before the surface (shown until 2026-12-24): of
  // what it adds to a tenth of the mean, for no one sees how black a black is.
  struct Errors {
    std::vector<std::array<double, 3>> all;  // right, ours, the half sphere's
    void Add(double mean, double right, double ours, double wide) {
      all.push_back({right / mean + 0.1, ours / mean + 0.1, wide / mean + 0.1});
    }
    void Print(const char* name, double* rms, double* bright) {
      std::sort(all.begin(), all.end());
      double sums[4] = {}, top = 0, top_wide = 0;
      const size_t from = all.size() * 9 / 10;
      for (size_t i = 0; i < all.size(); ++i) {
        const double ours = std::log2(all[i][1] / all[i][0]), wide = std::log2(all[i][2] / all[i][0]);
        sums[0] += ours * ours;
        sums[1] += wide * wide;
        if (i >= from) top += ours, top_wide += wide;
      }
      const double n = static_cast<double>(all.size()), n_top = static_cast<double>(all.size() - from);
      *rms = std::sqrt(sums[0] / n);
      *bright = top / n_top;
      std::printf(
          "The light's shape, %s: %.2f stops off (the half sphere's light %.2f), the brightest tenth %+.2f (%+.2f)\n",
          name, *rms, std::sqrt(sums[1] / n), *bright, top_wide / n_top);
    }
  } lobes[2], strands[2];  // of the spots, and of the skies
  double length_off = 0, mean_off = 0, second_off = 0, kept = 0;
  size_t spots = 0;
  for (size_t i = 4; i < kQueries; ++i) {
    const Case& c = cases[i];
    for (int k = 0; k < 4; ++k) {
      const Light& light = c.lights[k];
      if (k < 2) {
        const double cosine = 1 / std::tanh(light.k) - 1 / light.k, second = 1 - 3 * cosine / light.k;
        mean_off += std::pow(got(i, 0, k) / light.nits - 1, 2);
        length_off += std::pow(got(i, 1, k) / (light.share * cosine) - 1, 2);
        second_off += std::pow(got(i, 2, k) - light.share * second, 2);
        kept += got(i, 6, k) / got(i, 1, k);
        ++spots;
      }
      const size_t sky = k < 2 ? 0 : 1;
      const double mean = light.Mean();
      lobes[sky].Add(mean, Through(light, c.n, c.v, c.roughness), got(i, 4, k), got(i, 3, k));
      const double strand = OffStrand(light, c.t, c.v, c.out);
      if (strand > 0) strands[sky].Add(mean, strand, got(i, 5, k), got(i, 3, k));
    }
  }
  const double n = static_cast<double>(spots);
  mean_off = std::sqrt(mean_off / n);
  length_off = std::sqrt(length_off / n);
  second_off = std::sqrt(second_off / n);
  std::printf(
      "The light's shape off the texels: mean %.2f%%, first order %.2f%%, second %.3f; between two probes 25 degrees"
      " apart %.3f of its length\n",
      100 * mean_off, 100 * length_off, second_off, kept / n);
  check(mean_off < 0.02 && length_off < 0.025 && second_off < 0.05, "the texels do not give the light's shape");
  check(kept / n > 0.95 && kept / n < 1.02, "a window is another one between two probes that see it");
  double faint = 0;
  for (size_t i = 0; i < kQueries; ++i)
    for (int k = 0; k < 4; ++k) faint = std::max(faint, std::fabs(got(i, 9, k) / got(i, 7, k) - 1));
  std::printf("The light between two probes that see the place badly: %.3f%% off at the most\n", 100 * faint);
  check(faint < 0.001, "the light has another shape where every probe sees the place badly");
  double rms, bright;
  for (const size_t sky : {0, 1}) {
    lobes[sky].Print(sky ? "a sky through a rough surface's lobe" : "a spot through a rough surface's lobe", &rms,
                     &bright);
    check(rms < 0.4 && std::fabs(bright) < 0.2, "the light through a rough surface's lobe is off");
    strands[sky].Print(sky ? "a sky off a strand" : "a spot off a strand", &rms, &bright);
    check(rms < 0.4 && std::fabs(bright) < 0.2, "the light off a strand is off");
  }
}

}  // namespace ff7rt::test
