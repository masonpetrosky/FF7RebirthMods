// Offline check of the game's mist as our rays find it (src/atmosphere/mist.hlsl, src/atmosphere/mist.hlsli), on the
// volumes its fog pass had in a frame at the Mythril Mine's gate: a dark tunnel, and a wood in thick white mist beyond
// it. mist_test <dxc folder> <folder with shader.bin, view.bin, light.bin, takes.bin, sum_light.bin, sum_through.bin>
// [--gbv]
//   1. The game's pass is recognized, and its volumes and View are where mist.hlsl reads them.
//   2. Our sum of its volume along the view, on the CPU, is the game's own (its next pass's input): the units are
//   right.
//   3. A grid filled over some frames gives a ray what that volume gives it: rays from the camera, and rays between any
//      two places in view as a mirror's are.
//   4. The camera turned round: what it saw is still there. Turned round afresh: it is not. Without mist: nothing.
// Exit code 0 when all holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include "atmosphere/mist.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "common/dxc.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kMistLook.h"
#include "measure.hpp"

namespace {

namespace mist = ff7rt::mist;
using ff7rt::test::Gpu;
using ff7rt::test::Half;
using ff7rt::test::Percentile;
using Vec = std::array<float, 3>;

constexpr int kWide = 128, kHigh = 80, kDeep = 128;  // the game's textures
constexpr float kEnds = 20000;                       // and how far its mist goes (cm)

struct Ray {
  Vec origin;
  float t;
  Vec direction;
  float radiance;
};
static_assert(sizeof(Ray) == 32);

float Luminance(const float* c) {
  return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

// The game's volumes on the CPU.
class Volume {
 public:
  explicit Volume(const std::vector<uint8_t>& bytes) : v_(size_t{kWide} * kHigh * kDeep * 4) {
    for (size_t i = 0; i < v_.size() && i * 2 + 1 < bytes.size(); ++i) v_[i] = Half(&bytes[i * 2]);
  }
  const float* At(int x, int y, int z) const {
    x = std::clamp(x, 0, kWide - 1), y = std::clamp(y, 0, kHigh - 1), z = std::clamp(z, 0, kDeep - 1);
    return &v_[((size_t{0} + z) * kHigh + y) * kWide * 4 + size_t{4} * x];
  }
  // Between its points, `p` in texels (0.5 the first's centre).
  std::array<float, 4> Sample(Vec p) const {
    int low[3];
    float f[3];
    for (int k = 0; k < 3; ++k) {
      low[k] = static_cast<int>(std::floor(p[k] - 0.5f));
      f[k] = p[k] - 0.5f - static_cast<float>(low[k]);
    }
    std::array<float, 4> out = {};
    for (int i = 0; i < 8; ++i) {
      const float w = ((i & 1) ? f[0] : 1 - f[0]) * ((i & 2) ? f[1] : 1 - f[1]) * ((i & 4) ? f[2] : 1 - f[2]);
      const float* const c = At(low[0] + (i & 1), low[1] + ((i >> 1) & 1), low[2] + (i >> 2));
      for (int k = 0; k < 4; ++k) out[k] += w * c[k];
    }
    return out;
  }

 private:
  std::vector<float> v_;
};

struct View {
  explicit View(const std::vector<uint8_t>& b) : bytes(b) {}
  std::vector<uint8_t> bytes;
  float At(size_t at) const {
    float f = 0;
    memcpy(&f, &bytes[at], 4);
    return f;
  }
  Vec At3(size_t at) const { return {At(at), At(at + 4), At(at + 8)}; }
  std::array<float, 4> Times(size_t matrix, const std::array<float, 4>& p) const {
    std::array<float, 4> r = {};
    for (size_t c = 0; c < 4; ++c)
      for (size_t k = 0; k < 4; ++k) r[c] += p[k] * At(matrix + k * 16 + c * 4);
    return r;
  }
  // The place seen at `ndc` at a depth of `w` cm.
  Vec Place(float x, float y, float w) const {
    const Vec eye = At3(FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN);
    const auto far_off = Times(FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD, {x, y, 0.001f, 1});
    Vec p;
    for (int k = 0; k < 3; ++k) p[k] = far_off[k] / far_off[3] - eye[k];
    const auto clip = Times(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP, {p[0] + eye[0], p[1] + eye[1], p[2] + eye[2], 1});
    for (int k = 0; k < 3; ++k) p[k] = eye[k] + p[k] * w / clip[3];
    return p;
  }
};

struct Answer {
  Vec light = {};
  float through = 1;
};

// What the volume itself gives a ray, in steps far finer than ours. (Where a ray has left the view there is none.)
Answer Along(const View& view, const Volume& light, const Volume& takes, const Ray& ray) {
  Answer a;
  const Vec grid = view.At3(FF7RT_VIEW_MIST_GRID), z = view.At3(FF7RT_VIEW_MIST_DEPTHS);
  const float exposure = view.At(FF7RT_VIEW_PRE_EXPOSURE);
  constexpr int kSteps = 800;
  const float ds = std::min(ray.t, kEnds) / kSteps;
  for (int i = 0; i < kSteps; ++i) {
    const float t = (static_cast<float>(i) + 0.5f) * ds;
    const auto clip = view.Times(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP,
                                 {ray.origin[0] + t * ray.direction[0], ray.origin[1] + t * ray.direction[1],
                                  ray.origin[2] + t * ray.direction[2], 1});
    if (clip[3] <= 0) continue;
    const float slice = std::max(0.0f, std::log2(std::max(clip[3] * z[0] + z[1], 1e-6f)) * z[2]);
    if (slice > grid[2] - 1) continue;
    const Vec at = {(0.5f + 0.5f * clip[0] / clip[3]) * grid[0], (0.5f - 0.5f * clip[1] / clip[3]) * grid[1],
                    slice + 0.5f};
    const auto l = light.Sample(at), k = takes.Sample(at);
    const float by = k[3] + (k[0] + k[1] + k[2]) / 3;
    const float part = by * ds > 1e-6f ? (1 - std::exp(-by * ds)) / by : ds;
    for (int c = 0; c < 3; ++c) a.light[c] += a.through * l[c] / exposure * part;
    a.through *= std::exp(-by * ds);
  }
  return a;
}

ID3D12Resource* UploadVolume(Gpu& gpu, const std::vector<uint8_t>& bytes) {
  D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
  desc.Width = kWide;
  desc.Height = kHigh;
  desc.DepthOrArraySize = kDeep;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.SampleDesc.Count = 1;
  ID3D12Resource* volume = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&volume))))
    return nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot = {};
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &foot, nullptr, nullptr, nullptr);
  ID3D12Resource* const staging = gpu.Upload(bytes);  // (its rows are 1024 bytes: aligned as they are)
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    D3D12_TEXTURE_COPY_LOCATION to = {volume, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, from = {};
    from.pResource = staging;
    from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    from.PlacedFootprint = foot;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    ff7rt::compute::Transition(list, volume, D3D12_RESOURCE_STATE_COPY_DEST,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  });
  staging->Release();
  return volume;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 3) {
    std::printf("usage: mist_test <dxc folder> <folder> [--gbv]\n");
    return 2;
  }
  const std::filesystem::path folder = argv[2];
  const bool gbv = argc > 3 && std::string(argv[3]) == "--gbv";
  ff7rt::test::Checks check;
  Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  ff7rt::test::Timer timer(gpu);
  std::string error;
  ff7r::Dxc dxc;
  const std::filesystem::path dirs[] = {argv[1]};
  if (!dxc.Initialize(dirs, 1, &error) || !mist::Initialize(gpu.device, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  const auto file = [&](const char* name) { return ff7rt::test::ReadCaptureBuffer(folder / name); };

  // 1. The game's pass.
  const std::vector<uint8_t> shader = file("shader.bin");
  mist::Bindings at;
  check(mist::IsMistPass(shader.data(), shader.size()), "the game's pass is not recognized");
  check(mist::Describe(dxc, shader.data(), shader.size(), &at, &error), "its bindings: " + error);
  std::printf("  the game's pass: light t%u, takes t%u, View b%u\n", at.light.reg, at.takes.reg, at.view.reg);

  // 2. The units.
  View view(file("view.bin"));
  const std::vector<uint8_t> light_bytes = file("light.bin"), takes_bytes = file("takes.bin");
  const Volume light(light_bytes), takes(takes_bytes), sum_light(file("sum_light.bin")),
      sum_through(file("sum_through.bin"));
  const Vec grid = view.At3(FF7RT_VIEW_MIST_GRID), z = view.At3(FF7RT_VIEW_MIST_DEPTHS);
  const float exposure = view.At(FF7RT_VIEW_PRE_EXPOSURE);
  const Vec eye = view.At3(FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN);
  std::vector<Ray> from_eye;
  std::vector<Answer> game;
  for (int y = 3; y < static_cast<int>(grid[1]); y += 6)
    for (int x = 3; x < static_cast<int>(grid[0]); x += 6)
      for (const int slice : {60, 90, 110, 126}) {
        const float depth = (std::exp2(static_cast<float>(slice) / z[2]) - z[1]) / z[0];
        const Vec p = view.Place((static_cast<float>(x) + 0.5f) / grid[0] * 2 - 1,
                                 1 - (static_cast<float>(y) + 0.5f) / grid[1] * 2, depth);
        Ray ray = {eye, 0, {}, 0};
        for (int k = 0; k < 3; ++k) ray.direction[k] = p[k] - eye[k];
        ray.t = std::hypot(ray.direction[0], ray.direction[1], ray.direction[2]);
        for (float& d : ray.direction) d /= ray.t;
        if (ray.t > kEnds) continue;
        from_eye.push_back(ray);
        Answer a;
        for (int c = 0; c < 3; ++c) a.light[c] = sum_light.At(x, y, slice)[c] / exposure;
        const float* const t = sum_through.At(x, y, slice);
        a.through = (t[0] + t[1] + t[2]) / 3;
        game.push_back(a);
      }
  const auto compare = [&](const char* what, const std::vector<Answer>& ours, const std::vector<Answer>& theirs,
                           double half, double most) {
    std::vector<float> light_off, through_off;
    double sum = 0, wanted = 0;
    float brightest = 0;
    for (const Answer& a : theirs) brightest = std::max(brightest, Luminance(a.light.data()));
    for (size_t i = 0; i < ours.size(); ++i) {
      const float o = Luminance(ours[i].light.data()), t = Luminance(theirs[i].light.data());
      sum += o, wanted += t;
      light_off.push_back(std::fabs(o - t) / std::max(t, 0.05f * brightest));
      through_off.push_back(std::fabs(ours[i].through - theirs[i].through));
    }
    std::printf(
        "  %s: %zu rays, up to %.0f nits; the light off by %.1f%% at the median and %.1f%% at the 90th percentile, "
        "%.3f of it in all; what comes through by %.3f and %.3f\n",
        what, ours.size(), brightest, 100 * Percentile(light_off, 0.5), 100 * Percentile(light_off, 0.9),
        sum / std::max(wanted, 1e-9), Percentile(through_off, 0.5), Percentile(through_off, 0.9));
    check(ours.size() > 100 && wanted > 0, std::string(what) + ": nothing to compare");
    check(Percentile(light_off, 0.5) <= half && Percentile(light_off, 0.9) <= most &&
              std::fabs(sum / std::max(wanted, 1e-9) - 1) <= 0.1 && Percentile(through_off, 0.9) <= most,
          std::string(what) + ": the mist is another");
  };
  const auto volume = [&](const std::vector<Ray>& rays) {
    std::vector<Answer> a;
    for (const Ray& r : rays) a.push_back(Along(view, light, takes, r));
    return a;
  };
  const std::vector<Answer> by_volume = volume(from_eye);
  compare("the volume along the view, against the game's sum", by_volume, game, 0.05, 0.15);

  // 3. The grid.
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap));
  const UINT step = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  ID3D12Resource* const volumes[2] = {UploadVolume(gpu, light_bytes), UploadVolume(gpu, takes_bytes)};
  for (UINT i = 0; i < 2; ++i) {
    D3D12_CPU_DESCRIPTOR_HANDLE to = heap->GetCPUDescriptorHandleForHeapStart();
    to.ptr += size_t{i} * step;
    gpu.device->CreateShaderResourceView(volumes[i], nullptr, to);
  }
  ID3D12Resource* const cells = gpu.Uav(mist::kMistEnd);
  ID3D12Resource* const seen = gpu.Upload(view.bytes);
  uint32_t frame = 0;
  const auto fill = [&](ID3D12GraphicsCommandList* list, ID3D12Resource* from, uint32_t flags) {
    list->SetDescriptorHeaps(1, &heap);
    mist::Inputs in;
    in.light = in.takes = heap->GetGPUDescriptorHandleForHeapStart();
    in.takes.ptr += step;
    in.view = from->GetGPUVirtualAddress();
    in.grid = cells->GetGPUVirtualAddress();
    in.frame = frame++;
    in.flags = flags;
    mist::Record(list, in);
  };
  const auto set_header = [&](uint32_t on) {
    ID3D12Resource* const word = gpu.Upload(&on, 4);
    gpu.Run([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(cells, mist::kMistAt, word, 0, 4); });
    word->Release();
  };
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0),
                                               ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1),
                                               ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0),
                                               ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1),
                                               ff7rt::compute::RootConstants(0, 0, 2)};
  ID3D12RootSignature* const root = ff7rt::compute::MakeRootSignature(gpu.device, params, "the look's", &error);
  ID3D12PipelineState* const look =
      ff7rt::compute::MakePipeline(gpu.device, root, kMistLook, sizeof(kMistLook), "the look", &error);
  if (look == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  // What comes along rays, the mean of `tries`: the light with nothing behind it, and what comes through of a light of
  // `kBehind` behind; and how much one ray's luminance strays from the mean, in parts of it.
  constexpr float kBehind = 1000;
  std::vector<float> strays;
  const auto ask = [&](std::vector<Ray> rays, uint32_t tries) {
    std::vector<Answer> a(rays.size());
    strays.clear();
    for (const float behind : {0.0f, kBehind}) {
      for (Ray& r : rays) r.radiance = behind;
      ID3D12Resource* const in = gpu.Upload(rays);
      ID3D12Resource* const out = gpu.Uav(rays.size() * 16);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetComputeRootSignature(root);
        list->SetPipelineState(look);
        list->SetComputeRootShaderResourceView(0, in->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(1, cells->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(2, out->GetGPUVirtualAddress());
        list->SetComputeRootConstantBufferView(3, seen->GetGPUVirtualAddress());
        const uint32_t constants[2] = {static_cast<uint32_t>(rays.size()), tries};
        list->SetComputeRoot32BitConstants(4, 2, constants, 0);
        list->Dispatch((constants[0] + 63) / 64, 1, 1);
      });
      const std::vector<float> c = gpu.ReadArray<float>(out, rays.size() * 4);
      for (size_t i = 0; i < rays.size(); ++i) {
        if (behind == 0) {
          for (int k = 0; k < 3; ++k) a[i].light[k] = c[i * 4 + k];
          const float y = Luminance(&c[i * 4]);
          if (y > 1) strays.push_back(std::sqrt(std::max(0.0f, c[i * 4 + 3] - y * y)) / y);
        } else {
          a[i].through = (c[i * 4 + 1] - a[i].light[1]) / kBehind;
        }
      }
      in->Release();
      out->Release();
    }
    return a;
  };
  set_header(1);
  for (int i = 0; i < 48; ++i)
    gpu.Run([&](ID3D12GraphicsCommandList* list) { fill(list, seen, i == 0 ? mist::kMistAtOnce : 0); });
  const std::vector<Answer> grid_from_eye = ask(from_eye, 256);
  compare("the grid along the view, against the game's sum", grid_from_eye, game, 0.10, 0.25);

  // A mirror's rays: from a place near the camera to one far off, both in view.
  std::mt19937 random(7);
  std::uniform_real_distribution<float> part(0, 1);
  std::vector<Ray> mirrored;
  while (mirrored.size() < 600) {
    const Vec a = view.Place(part(random) * 1.8f - 0.9f, part(random) * 1.8f - 0.9f, 200 + 2800 * part(random));
    const Vec b = view.Place(part(random) * 1.8f - 0.9f, part(random) * 1.8f - 0.9f, 3000 + 14000 * part(random));
    Ray ray = {a, 0, {}, 0};
    for (int k = 0; k < 3; ++k) ray.direction[k] = b[k] - a[k];
    ray.t = std::hypot(ray.direction[0], ray.direction[1], ray.direction[2]);
    for (float& d : ray.direction) d /= ray.t;
    if (ray.t < kEnds) mirrored.push_back(ray);
  }
  const std::vector<Answer> mirror_wanted = volume(mirrored), mirror_ours = ask(mirrored, 256);
  compare("the grid along a mirror's rays, against the volume", mirror_ours, mirror_wanted, 0.10, 0.25);
  std::printf("  one ray strays from the mean by %.2f of it at the median, %.2f at the 90th percentile\n",
              Percentile(strays, 0.5), Percentile(strays, 0.9));
  check(Percentile(strays, 0.5) < 0.35, "one ray says too little");

  const double ms = timer.Median(33, [&](ID3D12GraphicsCommandList* list) { fill(list, seen, 0); });
  std::printf("  a frame's fill %.3f ms\n", ms);

  // 4. The camera turned round: its view, up and forward the other way.
  View behind = view;
  for (size_t c = 0; c < 4; ++c) {
    // clip = p * M with p from the camera: the rows of x, y and z the other way, the last so that the camera stays.
    float row[4] = {};
    for (size_t k = 0; k < 4; ++k) row[k] = view.At(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP + k * 16 + c * 4);
    for (size_t k = 0; k < 3; ++k) {
      row[3] += 2 * eye[k] * row[k];
      row[k] = -row[k];
    }
    for (size_t k = 0; k < 4; ++k)
      memcpy(&behind.bytes[FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP + k * 16 + c * 4], &row[k], 4);
  }
  ID3D12Resource* const turned = gpu.Upload(behind.bytes);
  for (int i = 0; i < 16; ++i) gpu.Run([&](ID3D12GraphicsCommandList* list) { fill(list, turned, 0); });
  // (Not rays that end at the camera's own cells, which both views fill.)
  compare("after the camera turned round", ask(mirrored, 256), mirror_wanted, 0.10, 0.25);
  gpu.Run([&](ID3D12GraphicsCommandList* list) { fill(list, turned, mist::kMistAtOnce | mist::kMistAfresh); });
  float left = 0, wanted = 0;
  for (const Answer& a : ask(mirrored, 16)) left += Luminance(a.light.data());
  for (const Answer& a : mirror_wanted) wanted += Luminance(a.light.data());
  std::printf("  another place: %.3f of the light left\n", left / wanted);
  check(left < 0.05f * wanted, "the mist of another place is still there");
  gpu.Run([&](ID3D12GraphicsCommandList* list) { fill(list, seen, mist::kMistAtOnce); });
  set_header(0);
  for (const Answer& a : ask(mirrored, 1))
    if (a.light[0] != 0 || std::fabs(a.through - 1) > 1e-6f) {
      check(false, "mist without mist");
      break;
    }

  const UINT64 errors = gpu.DebugErrors();
  check(errors == 0, std::to_string(errors) + " debug layer errors");
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
