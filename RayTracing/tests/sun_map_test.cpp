// Offline check of the sun's shade from what our scene has not seen: the game's shadow map of the whole level copied
// round the camera (src/direct/sun_map.hlsl, sun_map.cpp) and asked (sun_map.hlsli).
// sun_map_test <dxc folder> [<folder of tools/rdc/rdc_static_shadow.py>...] [--gbv]
// On a level made here, four towers on a plain at 80 m to 2.2 km from the camera, whose shade is known:
//   1. The game's constants give the map back that they were made from (FromGame).
//   2. A copy made at once holds what the game's own reading says at the points it is taken at, on every level; one
//      that has followed the camera, by a block, by many and by a jump, is the copy made where it stands.
//   3. A tile that comes into memory is in the copy within kTurns frames; another light, or other tiles, make it anew;
//      the same light with the noise the game's matrices have does not.
//   4. The towers' shade falls where it does, none on the sunny ground nor on the towers' own sunny walls; none nearer
//      than the map counts from, none for another sun, none past the map.
// On the frames given, the buffers and constants of the game's own pass (MainStaticShadowPS):
//   5. The pass is recognized (Describe), the light goes as the View says, the copy is right as in 2.
//   6. Asked from where the game's cascades fade out, it calls dark hardly a pixel that the game's finished sun shadow
//      has lit, and past them it knows a fair part of the shade. (Asked at every distance: printed.)
// Its times are printed. Exit code 0 when all holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include "direct/sun_map.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

#include "common/dxc.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kSunMapLook.h"

namespace {

namespace map = ff7rt::sun_map;
using ff7rt::test::Gpu;
using ff7rt::test::ReadArray;
using ff7rt::test::ReadFile;

struct Vec {
  double x = 0, y = 0, z = 0;
};
Vec operator+(Vec a, Vec b) {
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}
Vec operator-(Vec a, Vec b) {
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}
Vec operator*(Vec a, double k) {
  return {a.x * k, a.y * k, a.z * k};
}
double Dot(Vec a, Vec b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec Cross(Vec a, Vec b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double Length(Vec a) {
  return std::sqrt(Dot(a, a));
}
Vec Unit(Vec a) {
  return a * (1 / std::max(Length(a), 1e-30));
}
Vec Read3(const uint8_t* p) {
  float f[3];
  memcpy(f, p, sizeof(f));
  return {f[0], f[1], f[2]};
}
float ReadFloat(const uint8_t* p) {
  float f;
  memcpy(&f, p, sizeof(f));
  return f;
}

constexpr int32_t kTile = 1 << map::kSunMapTileLog2;  // the game's, in texels

// The game's buffers, as its pass over the scene has them bound.
struct Tiles {
  int32_t range[4] = {};
  std::vector<uint32_t> loaded;
  std::vector<int32_t> tiles;
  std::vector<uint32_t> depths;  // two texels a word
  std::vector<float> ranges;     // two a tile

  // How far along its way the light comes at one of the map's texels (its MainStaticShadowPS's reading).
  float At(int64_t x, int64_t y) const {
    const int64_t tx = x >> map::kSunMapTileLog2, ty = -(y >> map::kSunMapTileLog2);
    if (tx < range[0] || ty < range[1] || tx >= range[2] || ty >= range[3]) return map::kSunMapOpen;
    const auto index = static_cast<size_t>((ty - range[1]) * (range[2] - range[0]) + tx - range[0]);
    if (((loaded[index >> 5] >> (index & 31)) & 1) == 0) return map::kSunMapOpen;
    const int32_t at = tiles[index];
    if (at < 0) return map::kSunMapOpen;
    const size_t texel = (static_cast<size_t>(at) << 16) + (static_cast<size_t>(y & (kTile - 1)) << 8) +
                         static_cast<size_t>(x & (kTile - 1));
    const uint32_t d = (depths[texel >> 1] >> ((texel & 1) * 16)) & 0xFFFF;
    if (d == 0xFFFF) return map::kSunMapOpen;
    return ranges[size_t{2} * static_cast<size_t>(at)] +
           ranges[size_t{2} * static_cast<size_t>(at) + 1] * (static_cast<float>(d) / 65535.0f);
  }
};

// They on the GPU, a descriptor each, in sun_map.hlsl's order.
class Bound {
 public:
  Bound(Gpu& gpu, const Tiles& t) {
    D3D12_DESCRIPTOR_HEAP_DESC desc = {};
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.NumDescriptors = map::kBuffers;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap_));
    const auto add = [&](uint32_t i, const auto& values, DXGI_FORMAT format, size_t stride) {
      const size_t bytes = values.size() * sizeof(values[0]);
      buffers_[i] = gpu.Default(values.data(), bytes);
      D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
      view.Format = format;
      view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      view.Buffer.NumElements = static_cast<UINT>(bytes / stride);
      const UINT step = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart();
      cpu.ptr += size_t{i} * step;
      gpu.device->CreateShaderResourceView(buffers_[i], &view, cpu);
      in.buffers[i] = heap_->GetGPUDescriptorHandleForHeapStart();
      in.buffers[i].ptr += uint64_t{i} * step;
    };
    add(0, t.loaded, DXGI_FORMAT_R32_UINT, 4);
    add(1, t.tiles, DXGI_FORMAT_R32_SINT, 4);
    add(2, t.depths, DXGI_FORMAT_R32_UINT, 4);
    add(3, t.ranges, DXGI_FORMAT_R32G32_FLOAT, 8);
  }
  ~Bound() {
    for (ID3D12Resource* b : buffers_) ff7rt::compute::Release(b);
    ff7rt::compute::Release(heap_);
  }
  Bound(const Bound&) = delete;
  Bound& operator=(const Bound&) = delete;

  // A frame's copy, as the add-on records it. The parts it was made in.
  size_t Copy(Gpu& gpu, ID3D12Resource* into, map::Follower& follower, const map::Light& light, const float camera[3]) {
    const std::vector<map::Part>& parts = follower.Move(light, camera);
    gpu.Run([&](ID3D12GraphicsCommandList* list) { Record(list, into, follower, parts); });
    return parts.size();
  }
  void Record(ID3D12GraphicsCommandList* list, ID3D12Resource* into, const map::Follower& follower,
              const std::vector<map::Part>& parts) {
    list->SetDescriptorHeaps(1, &heap_);
    in.map = into->GetGPUVirtualAddress();
    map::Record(list, in, follower, parts);
  }
  map::Inputs in;

 private:
  ID3D12DescriptorHeap* heap_ = nullptr;
  ID3D12Resource* buffers_[map::kBuffers] = {};
};

// The milliseconds a list's recorded work takes, the median of a few runs.
double Milliseconds(Gpu& gpu, int runs, const std::function<void(ID3D12GraphicsCommandList*)>& record) {
  ID3D12QueryHeap* heap = nullptr;
  const D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
  gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap));
  ID3D12Resource* const result = gpu.Uav(256);
  UINT64 frequency = 1;
  gpu.queue()->GetTimestampFrequency(&frequency);
  std::vector<double> ms;
  for (int i = 0; i < runs; ++i) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->EndQuery(heap, D3D12_QUERY_TYPE_TIMESTAMP, 0);
      record(list);
      ff7rt::compute::UavBarrier(list);
      list->EndQuery(heap, D3D12_QUERY_TYPE_TIMESTAMP, 1);
      list->ResolveQueryData(heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, result, 0);
    });
    const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(result, 2);
    ms.push_back(static_cast<double>(t[1] - t[0]) * 1000 / static_cast<double>(frequency));
  }
  std::sort(ms.begin(), ms.end());
  result->Release();
  heap->Release();
  return ms[ms.size() / 2];
}

// Places asked one by one (tests/sun_map.hlsl).
struct Point {
  float place[3], normal[3];
};
class Looker {
 public:
  explicit Looker(Gpu& gpu) : gpu_(gpu) {
    using namespace ff7rt::compute;
    std::string error;
    root_ = MakeRootSignature(gpu.device,
                              {RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0), RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1),
                               RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1),
                               RootConstants(0, 0, 4)},
                              "the look", &error);
    if (root_ != nullptr)
      pipeline_ = MakePipeline(gpu.device, root_, kSunMapLook, sizeof(kSunMapLook), "the look", &error);
    if (pipeline_ == nullptr) std::printf("%s\n", error.c_str());
  }
  bool ready() const { return pipeline_ != nullptr; }
  std::vector<float> At(ID3D12Resource* copy, const std::vector<uint8_t>& view, Vec to_sun,
                        const std::vector<Point>& points, double* ms = nullptr) {
    if (points.empty()) return {};
    ID3D12Resource* const asked = gpu_.Default(points.data(), points.size() * sizeof(Point));
    ID3D12Resource* const shade = gpu_.Uav(points.size() * 4);
    std::vector<uint8_t> bytes = view;
    bytes.resize(std::max<size_t>((bytes.size() + 255) & ~size_t{255}, FF7RT_VIEW_ROWS * 16));
    ID3D12Resource* const cb = gpu_.Upload(bytes);
    struct {
      float to_sun[3];
      uint32_t count;
    } k = {{static_cast<float>(to_sun.x), static_cast<float>(to_sun.y), static_cast<float>(to_sun.z)},
           static_cast<uint32_t>(points.size())};
    const uint32_t groups = (k.count + 63) / 64;
    const auto record = [&](ID3D12GraphicsCommandList* list) {
      list->SetComputeRootSignature(root_);
      list->SetComputeRootShaderResourceView(0, asked->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(1, copy->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(2, shade->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(3, cb->GetGPUVirtualAddress());
      list->SetComputeRoot32BitConstants(4, 4, &k, 0);
      list->SetPipelineState(pipeline_);
      list->Dispatch(std::min(groups, 1024u), (groups + 1023) / 1024, 1);
    };
    gpu_.Run(record);
    std::vector<float> out = gpu_.ReadArray<float>(shade, points.size());
    if (ms != nullptr) *ms = Milliseconds(gpu_, 9, record);
    for (ID3D12Resource* r : {asked, shade, cb}) r->Release();
    return out;
  }

 private:
  Gpu& gpu_;
  ID3D12RootSignature* root_ = nullptr;
  ID3D12PipelineState* pipeline_ = nullptr;
};

struct Copied {
  std::vector<uint8_t> bytes;  // from kSunMapAt on
  explicit Copied(Gpu& gpu, ID3D12Resource* copy)
      : bytes(gpu.Read(copy, map::kSunMapEnd - map::kSunMapAt, map::kSunMapAt)) {}
  float Texel(uint32_t level, int64_t x, int64_t y) const {
    const auto ux = static_cast<uint32_t>(x & (map::kSunMapWide - 1)),
               uy = static_cast<uint32_t>(y & (map::kSunMapWide - 1));
    const uint32_t block = (uy / map::kSunMapBlock) * map::kSunMapBlocks + ux / map::kSunMapBlock;
    const uint32_t inner = (uy % map::kSunMapBlock) * map::kSunMapBlock + ux % map::kSunMapBlock;
    return ReadFloat(&bytes[map::kSunMapTexelsAt - map::kSunMapAt +
                            size_t{4} * (level * map::kSunMapWide * map::kSunMapWide +
                                         block * map::kSunMapBlock * map::kSunMapBlock + inner)]);
  }
};

// Whether a copy round `camera_block` is what the game's reading says it is: the texels of it that are not.
size_t Unlike(const Copied& copy, const Tiles& tiles, const int32_t camera_block[2], size_t* shaded) {
  size_t unlike = 0;
  *shaded = 0;
  for (uint32_t level = 0; level < map::kSunMapLevels; ++level) {
    const uint32_t shift = map::kSunMapCoarserLog2 * level;
    const int64_t size = int64_t{1} << shift, apart = std::max<int64_t>(size / 2, 1);
    constexpr int64_t kSide = map::kSunMapBlocks, kBlock = map::kSunMapBlock;
    const int64_t x0 = ((camera_block[0] >> shift) - kSide / 2) * kBlock,
                  y0 = ((camera_block[1] >> shift) - kSide / 2) * kBlock;
    for (int64_t y = y0; y < y0 + map::kSunMapWide; ++y)
      for (int64_t x = x0; x < x0 + map::kSunMapWide; ++x) {
        float farthest = -map::kSunMapOpen;
        for (int64_t j = -1; j <= 1; ++j)
          for (int64_t i = -1; i <= 1; ++i)
            farthest = std::max(farthest, tiles.At(x * size + size / 2 + i * apart, y * size + size / 2 + j * apart));
        const float has = copy.Texel(level, x, y);
        unlike += !(std::fabs(has - farthest) <= 0.1f);  // (a float's last place, ten kilometres along the light)
        *shaded += farthest < map::kSunMapOpen;
      }
  }
  return unlike;
}

// ---- The level made here.

struct Box {
  Vec low, high;
};

struct Level {
  Vec light = Unit({0.55, 0.35, -0.76});                                           // the way it goes
  Vec across, up;                                                                  // the map's x and y
  std::vector<Box> towers = {{{8000, -1500, 0}, {11000, 1500, 9000}},              // 80 m from the camera
                             {{-3000, 14000, 0}, {1000, 18000, 6000}},             // 140 m
                             {{42000, 20000, 0}, {50000, 30000, 25000}},           // 500 m
                             {{-160000, -160000, 0}, {-130000, -130000, 60000}}};  // 2 km
  double origin[3] = {3.25 * kTile, -1.75 * kTile, 500000};  // where the world's middle is in the map (texels; cm)
  Tiles tiles;

  // Whether the light on its way to `p` meets a tower, and how far before it.
  bool Shaded(Vec p, double* before) const {
    *before = 0;
    bool any = false;
    for (const Box& b : towers) {
      double from = -1e30, to = 0;  // along the light, up to p itself
      const double at[3] = {p.x, p.y, p.z}, way[3] = {light.x, light.y, light.z};
      const double low[3] = {b.low.x, b.low.y, b.low.z}, high[3] = {b.high.x, b.high.y, b.high.z};
      for (int i = 0; i < 3; ++i) {
        const double a = (low[i] - at[i]) / way[i], c = (high[i] - at[i]) / way[i];
        from = std::max(from, std::min(a, c));
        to = std::min(to, std::max(a, c));
      }
      if (from < to) {
        any = true;
        *before = std::max(*before, -from);
      }
    }
    return any;
  }
  // The first thing in the light's way at a place of the map (cm along the light, the world's middle at 0).
  double First(double x, double y) const {
    const Vec p = across * x + up * y;
    double first = -Dot(p, {0, 0, 1}) / light.z;  // the plain, z = 0
    for (const Box& b : towers) {
      double from = -1e30, to = 1e30;
      const double at[3] = {p.x, p.y, p.z}, way[3] = {light.x, light.y, light.z};
      const double low[3] = {b.low.x, b.low.y, b.low.z}, high[3] = {b.high.x, b.high.y, b.high.z};
      for (int i = 0; i < 3; ++i) {
        const double a = (low[i] - at[i]) / way[i], c = (high[i] - at[i]) / way[i];
        from = std::max(from, std::min(a, c));
        to = std::min(to, std::max(a, c));
      }
      if (from < to) first = std::min(first, from);
    }
    return first;
  }

  Level() {
    across = Unit(Cross({0, 0, 1}, light));
    up = Cross(light, across);
    // The tiles that have a tower's shade in them or the ground near it; the others are not there, as over open sea.
    tiles.range[0] = -40;
    tiles.range[1] = -40;
    tiles.range[2] = 40;
    tiles.range[3] = 40;
    const int32_t wide = tiles.range[2] - tiles.range[0], high = tiles.range[3] - tiles.range[1];
    tiles.tiles.assign(size_t{1} * wide * high, -1);
    tiles.loaded.assign((tiles.tiles.size() + 31) / 32, 0xFFFFFFFFu);
    constexpr double kTexel = 40;
    for (const Box& b : towers) {
      double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
      for (int c = 0; c < 8; ++c) {
        const Vec p = {(c & 1) ? b.high.x : b.low.x, (c & 2) ? b.high.y : b.low.y, (c & 4) ? b.high.z : b.low.z};
        x0 = std::min(x0, Dot(p, across));
        x1 = std::max(x1, Dot(p, across));
        y0 = std::min(y0, Dot(p, up));
        y1 = std::max(y1, Dot(p, up));
      }
      const auto tile = [&](double cm, double from) {
        return static_cast<int32_t>(std::floor((cm / kTexel + from) / kTile));
      };
      for (int32_t ty = tile(y0, origin[1]); ty <= tile(y1, origin[1]); ++ty)
        for (int32_t tx = tile(x0, origin[0]); tx <= tile(x1, origin[0]); ++tx) Make(tx, ty);
    }
  }
  void Make(int32_t tx, int32_t ty) {
    const int32_t col = tx - tiles.range[0], row = -ty - tiles.range[1];
    int32_t& slot = tiles.tiles[static_cast<size_t>(row) * (tiles.range[2] - tiles.range[0]) + col];
    if (slot >= 0) return;
    slot = static_cast<int32_t>(tiles.ranges.size() / 2);
    std::vector<double> d(size_t{kTile} * kTile);
    double least = 1e30, most = -1e30;
    for (int32_t y = 0; y < kTile; ++y)
      for (int32_t x = 0; x < kTile; ++x) {
        const double at =
            First((tx * double{kTile} + x + 0.5 - origin[0]) * 40, (ty * double{kTile} + y + 0.5 - origin[1]) * 40) +
            origin[2];
        d[static_cast<size_t>(y) * kTile + x] = at;
        least = std::min(least, at);
        most = std::max(most, at);
      }
    tiles.ranges.push_back(static_cast<float>(least));
    tiles.ranges.push_back(static_cast<float>(most - least + 1));
    const size_t first = tiles.depths.size();
    tiles.depths.resize(first + d.size() / 2);
    for (size_t i = 0; i < d.size(); ++i) {
      const auto v = static_cast<uint32_t>(std::clamp((d[i] - least) / (most - least + 1) * 65535, 0.0, 65534.0));
      tiles.depths[first + i / 2] |= v << ((i & 1) * 16);
    }
  }
  // What takes a world place to the map, as sun_map.hpp has it.
  void ToMap(double out[3][4]) const {
    const Vec rows[3] = {across * (1 / 40.0), up * (1 / 40.0), light};
    for (int i = 0; i < 3; ++i) {
      out[i][0] = rows[i].x;
      out[i][1] = rows[i].y;
      out[i][2] = rows[i].z;
      out[i][3] = origin[i];
    }
  }
};

// A camera at `eye` (world) looking along `ahead`: the View and the $Globals the game would have for the level's map.
void GameConstants(const Level& level, Vec eye, Vec ahead, double turn, std::vector<uint8_t>* view, uint8_t* globals) {
  const Vec front = Unit(ahead), right = Unit(Cross({0, 0, 1}, front)), top = Cross(front, right);
  const Vec pre = {-eye.x + 12.5, -eye.y - 3.25, -eye.z + 1};  // (not just the camera's place, as the game's is)
  const Vec eye_t = eye + pre;
  constexpr double kNear = 10, kFovX = 0.9, kFovY = 1.6;
  // Row vectors: clip = translated world * clip_of. Reverse z, far away at 0.
  double clip_of[4][4] = {};
  const Vec axes[3] = {right, top, front};
  const double zoom[3] = {kFovX, kFovY, 1};
  for (int c = 0; c < 3; ++c) {
    const Vec a = axes[c] * zoom[c];
    const int to = c == 2 ? 3 : c;
    clip_of[0][to] = a.x;
    clip_of[1][to] = a.y;
    clip_of[2][to] = a.z;
    clip_of[3][to] = -Dot(eye_t, a);
  }
  clip_of[3][2] = kNear;
  // The way back, translated world = clip * world_of: along each axis by its share of clip.
  double world_of[4][4] = {};
  const auto set = [&](int row, Vec v, double w) {
    world_of[row][0] = v.x;
    world_of[row][1] = v.y;
    world_of[row][2] = v.z;
    world_of[row][3] = w;
  };
  set(0, right * (1 / kFovX), 0);
  set(1, top * (1 / kFovY), 0);
  set(2, eye_t * (1 / kNear), 1 / kNear);
  set(3, front, 0);
  view->assign(4096, 0);
  const auto put = [&](size_t at, const double* v, int n, uint8_t* into) {
    for (int i = 0; i < n; ++i) {
      const auto f = static_cast<float>(v[i]);
      memcpy(into + at + size_t{4} * i, &f, 4);
    }
  };
  put(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP, clip_of[0], 16, view->data());
  put(FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD, world_of[0], 16, view->data());
  const double eyes[3] = {eye.x, eye.y, eye.z}, eyes_t[3] = {eye_t.x, eye_t.y, eye_t.z},
               pres[3] = {pre.x, pre.y, pre.z};
  put(FF7RT_VIEW_WORLD_CAMERA_ORIGIN, eyes, 3, view->data());
  put(FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, eyes_t, 3, view->data());
  put(FF7RT_VIEW_PRE_VIEW_TRANSLATION, pres, 3, view->data());
  // Its matrix takes (x * depth, y * depth, depth, 1) to tiles and cm: along right, top and front, then the eye itself.
  double to_map[3][4];
  level.ToMap(to_map);
  double to_shadow[4][4] = {};
  const Vec from[3] = {right * (1 / kFovX), top * (1 / kFovY), front};
  for (int c = 0; c < 3; ++c) {
    const double scale = c < 2 ? 1.0 / kTile : 1;
    const Vec row = {to_map[c][0] * scale, to_map[c][1] * scale, to_map[c][2] * scale};
    for (int i = 0; i < 3; ++i) to_shadow[i][c] = Dot(from[i], row) * (1 + turn);
    to_shadow[3][c] = Dot(eye, row) + to_map[c][3] * scale;
  }
  to_shadow[3][3] = 1;
  memset(globals, 0, map::kGlobalsBytes);
  put(map::kToShadowAt, to_shadow[0], 16, globals);
  memcpy(globals + map::kTileRangeAt, level.tiles.range, sizeof(level.tiles.range));
}

void MadeUp(Gpu& gpu, Looker& looker, ff7rt::test::Checks& check) {
  std::printf("== a level made here\n");
  Level level;
  std::printf("  %zu tiles\n", level.tiles.ranges.size() / 2);
  // 1. The constants.
  const Vec eye = {0, 0, 170};
  std::vector<uint8_t> view;
  uint8_t globals[map::kGlobalsBytes];
  GameConstants(level, eye, {1, 0.2, -0.1}, 0, &view, globals);
  map::Light light;
  check(map::FromGame(globals, view.data(), &light), "the game's constants make no map");
  double meant[3][4];
  level.ToMap(meant);
  double off = 0;
  for (int c = 0; c < 3; ++c)
    for (const Vec p : {Vec{0, 0, 0}, Vec{90000, -40000, 3000}, Vec{-150000, -150000, 0}}) {
      const auto at = [&](const double m[4]) { return m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3]; };
      off = std::max(off, std::fabs(at(light.to_map[c]) - at(meant[c])));
    }
  std::printf("  the map out of the game's constants is off by at most %.3g texels or cm, 2 km round\n", off);
  check(off < 0.05, "the map out of the game's constants is another");
  {
    uint8_t odd[map::kGlobalsBytes];
    memcpy(odd, globals, sizeof(odd));
    map::Light none;
    memset(odd + map::kTileRangeAt, 0, 16);
    check(!map::FromGame(odd, view.data(), &none), "a map of no tiles was taken");
    memcpy(odd, globals, sizeof(odd));
    for (size_t at = map::kToShadowAt; at < map::kToShadowAt + 64; at += 16) {
      const float half = 0.5f * ReadFloat(odd + at);
      memcpy(odd + at, &half, 4);
    }
    check(!map::FromGame(odd, view.data(), &none), "tiles of another size were taken");
    memset(odd + map::kToShadowAt, 0, 64);
    check(!map::FromGame(odd, view.data(), &none), "a matrix of nothing was taken");
  }

  // 2. The copy, whole; then followed.
  Bound bound(gpu, level.tiles);
  ID3D12Resource* const copy = gpu.Uav(map::kSunMapEnd);
  ID3D12Resource* const anew = gpu.Uav(map::kSunMapEnd);
  map::Follower follower;
  float camera[3] = {static_cast<float>(eye.x), static_cast<float>(eye.y), static_cast<float>(eye.z)};
  size_t parts = bound.Copy(gpu, copy, follower, light, camera);
  check(parts == map::kSunMapLevels && follower.begun() == 1, "the first copy is not made whole");
  size_t shaded = 0;
  const size_t unlike = Unlike(Copied(gpu, copy), level.tiles, follower.camera_block(), &shaded);
  std::printf("  the whole copy: %zu texels with something in the light's way, %zu unlike the game's reading\n", shaded,
              unlike);
  check(shaded > 100000 && unlike == 0, "the copy is not what the game's map holds");
  const auto as_made_there = [&](const char* what) {
    map::Follower fresh;
    bound.Copy(gpu, anew, fresh, follower.light(), camera);
    check(gpu.Read(copy, map::kSunMapEnd - map::kSunMapAt, map::kSunMapAt) ==
              gpu.Read(anew, map::kSunMapEnd - map::kSunMapAt, map::kSunMapAt),
          std::string(what) + ": the copy that followed is not the one made there");
  };
  const float moves[][2] = {{700, 0},       {0, -650},       {-2000, 1900}, {5200, 4100},    {-300, -300},
                            {41000, -3000}, {-90000, 60000}, {120, 0},      {-15000, -15000}};
  for (const auto& m : moves) {
    camera[0] += m[0];
    camera[1] += m[1];
    parts = bound.Copy(gpu, copy, follower, light, camera);
    check(parts <= size_t{3} * map::kSunMapLevels, "more parts than a frame has");
    as_made_there("the camera moved on");
  }
  check(follower.begun() == 1, "the camera's moves made another map of it");
  camera[0] = std::numeric_limits<float>::quiet_NaN();
  check(follower.Move(light, camera).empty(), "a camera at no place has parts to fill");
  camera[0] = static_cast<float>(eye.x);
  camera[1] = static_cast<float>(eye.y);
  bound.Copy(gpu, copy, follower, light, camera);
  as_made_there("back where it was");

  // 3. Tiles that come in; the light as the game makes it anew each frame; another light.
  {
    Tiles before = level.tiles;
    // (The tile of the nearest tower: its foot's.)
    const auto at = [&](int c) { return light.to_map[c][0] * 9000 + light.to_map[c][3]; };
    const auto index = static_cast<size_t>((-(static_cast<int64_t>(std::floor(at(1))) >> 8) - before.range[1]) *
                                               (before.range[2] - before.range[0]) +
                                           (static_cast<int64_t>(std::floor(at(0))) >> 8) - before.range[0]);
    before.loaded[index >> 5] &= ~(1u << (index & 31));
    Bound without(gpu, before);
    follower.Forget();
    without.Copy(gpu, copy, follower, light, camera);
    size_t with_less = 0;
    check(Unlike(Copied(gpu, copy), before, follower.camera_block(), &with_less) == 0 && with_less < shaded,
          "a tile that is not in memory is in the copy");
    for (uint32_t f = 0; f < map::Follower::kTurns; ++f) bound.Copy(gpu, copy, follower, light, camera);
    as_made_there("a tile came in");
  }
  {
    const uint64_t begun = follower.begun();
    for (int f = 0; f < 40; ++f) {
      std::vector<uint8_t> v;
      uint8_t g[map::kGlobalsBytes];
      const Vec there = {eye.x + 37.0 * f, eye.y - 21.0 * f, eye.z + f};
      GameConstants(level, there, {std::cos(0.3 * f), std::sin(0.3 * f), -0.4 + 0.02 * f}, 0, &v, g);
      map::Light again;
      check(map::FromGame(g, v.data(), &again), "a frame's constants make no map");
      const float c[3] = {static_cast<float>(there.x), static_cast<float>(there.y), static_cast<float>(there.z)};
      follower.Move(again, c);
    }
    check(follower.begun() == begun, "the same light, made anew by the game each frame, was taken for another");
    map::Light other = light;
    other.to_map[0][3] += kTile;
    follower.Move(other, camera);
    check(follower.begun() == begun + 1, "another map's place was not seen");
    other.range[2] += 1;
    follower.Move(other, camera);
    check(follower.begun() == begun + 2, "other tiles were not seen");
    other.to_map[2][0] += 1e-3;
    follower.Move(other, camera);
    check(follower.begun() == begun + 3, "another light's way was not seen");
  }

  // 4. Where the shade falls.
  follower.Forget();
  bound.in.fade_from = -1;
  bound.in.fade_by = 1;
  bound.Copy(gpu, copy, follower, light, camera);
  const Vec to_sun = level.light * -1;
  const Vec pre = Read3(&view[FF7RT_VIEW_PRE_VIEW_TRANSLATION]);
  struct Asked {
    std::vector<Point> points;
    std::vector<double> distance;
    void Add(Vec at, Vec normal, Vec translation) {
      const Vec t = at + translation;
      points.push_back({{static_cast<float>(t.x), static_cast<float>(t.y), static_cast<float>(t.z)},
                        {static_cast<float>(normal.x), static_cast<float>(normal.y), static_cast<float>(normal.z)}});
      distance.push_back(Length(at));
    }
  };
  Asked dark, lit, walls;
  for (const Box& b : level.towers) {
    // The ground round the tower and as far as its shade goes. Its edges are left out by what a texel there covers.
    const Vec middle = (b.low + b.high) * 0.5;
    const double reach = Length(b.high - b.low);
    const double texel = Length(middle) < 18000 ? 40 : Length(middle) < 75000 ? 160 : 640;
    for (int j = 0; j < 200; ++j)
      for (int i = 0; i < 200; ++i) {
        const Vec at = {middle.x + (i / 100.0 - 1) * reach * 1.5, middle.y + (j / 100.0 - 1) * reach * 1.5, 0};
        if (at.x > b.low.x - texel && at.x < b.high.x + texel && at.y > b.low.y - texel && at.y < b.high.y + texel)
          continue;
        double before = 0, ignored = 0;
        const bool in_shade = level.Shaded(at, &before);
        bool sure = !in_shade || before > 16 * texel;
        for (const Vec way : {level.across, level.up})
          for (const double s : {-1.0, 1.0})
            sure = sure && level.Shaded(at + way * (s * 6 * texel), &ignored) == in_shade;
        if (sure) (in_shade ? dark : lit).Add(at, {0, 0, 1}, pre);
      }
    // Its walls and roof that the sun shines on.
    for (int j = 1; j < 60; ++j)
      for (int i = 1; i < 60; ++i) {
        const double u = i / 60.0, v = j / 60.0;
        const Vec size = b.high - b.low;
        const Vec on[3] = {{to_sun.x > 0 ? b.high.x : b.low.x, b.low.y + u * size.y, b.low.z + v * size.z},
                           {b.low.x + u * size.x, to_sun.y > 0 ? b.high.y : b.low.y, b.low.z + v * size.z},
                           {b.low.x + u * size.x, b.low.y + v * size.y, b.high.z}};
        const Vec normals[3] = {{to_sun.x > 0 ? 1.0 : -1.0, 0, 0}, {0, to_sun.y > 0 ? 1.0 : -1.0, 0}, {0, 0, 1}};
        for (int k = 0; k < 3; ++k) {
          double before = 0;
          if (!level.Shaded(on[k] + normals[k] * 0.5, &before)) walls.Add(on[k], normals[k], pre);
        }
      }
  }
  const auto share = [](const std::vector<float>& v, float above) {
    return static_cast<double>(std::count_if(v.begin(), v.end(), [&](float s) { return s > above; })) /
           static_cast<double>(std::max<size_t>(v.size(), 1));
  };
  const std::vector<float> in_dark = looker.At(copy, view, to_sun, dark.points),
                           in_light = looker.At(copy, view, to_sun, lit.points),
                           on_walls = looker.At(copy, view, to_sun, walls.points);
  std::printf(
      "  in the towers' shade %.4f of %zu places are called so; %.4f of %zu on the sunny ground, %.4f of %zu on "
      "sunny walls and roofs\n",
      share(in_dark, 0.99f), in_dark.size(), share(in_light, 0), in_light.size(), share(on_walls, 0), on_walls.size());
  check(in_dark.size() > 2000 && in_light.size() > 20000 && on_walls.size() > 5000, "hardly a place to ask at");
  check(share(in_dark, 0.99f) > 0.995, "the towers' shade is not all there");
  check(share(in_light, 0) == 0, "shade on the sunny ground");
  check(share(on_walls, 0) < 0.001, "a tower shades its own sunny side");
  // Past where the map counts from, and none for another sun.
  bound.in.fade_from = 12000;
  bound.in.fade_by = 1.0f / 6000;
  bound.Copy(gpu, copy, follower, light, camera);
  const std::vector<float> faded = looker.At(copy, view, to_sun, dark.points);
  size_t wrong = 0;
  for (size_t i = 0; i < faded.size(); ++i) {
    const double from_camera = Length(Vec{dark.points[i].place[0], dark.points[i].place[1], dark.points[i].place[2]} -
                                      Read3(&view[FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN]));
    const double counts = std::clamp((from_camera - 12000) / 6000, 0.0, 1.0);
    wrong += in_dark[i] > 0.99f && std::fabs(faded[i] - counts * in_dark[i]) > 0.001;
  }
  check(wrong == 0, "the map does not begin to count where it should (" + std::to_string(wrong) + " places)");
  check(share(looker.At(copy, view, Unit(to_sun + Vec{0.02, 0, 0}), dark.points), 0) == 0, "shade for another sun");
  {
    Asked beyond;
    beyond.Add({400000, 0, 0}, {0, 0, 1}, pre);
    beyond.Add({0, -900000, 0}, {0, 0, 1}, pre);
    beyond.Add({8000, 0, -5000}, {0, 0, 1}, pre);
    const std::vector<float> s = looker.At(copy, view, to_sun, beyond.points);
    check(s[0] == 0 && s[1] == 0, "shade past the map's end");
  }
  copy->Release();
  anew->Release();
}

// ---- A frame of the game's.

void Frame(Gpu& gpu, Looker& looker, const ff7r::Dxc& dxc, const std::filesystem::path& dir, ff7rt::test::Checks& check,
           bool gbv) {
  const std::string name = dir.filename().string();
  std::printf("== %s\n", name.c_str());
  // 5. The pass, its light, the copy.
  const std::vector<uint8_t> shader = ReadFile(dir / "shader.bin"), globals = ReadFile(dir / "globals.bin"),
                             view = ReadFile(dir / "view.bin");
  if (shader.empty() || globals.size() < map::kGlobalsBytes || view.size() < 4096)
    return check(false, name + ": not there");
  map::Bindings bindings;
  std::string why;
  check(map::Describe(dxc, shader.data(), shader.size(), &bindings, &why), name + ": " + why);
  map::Light light;
  if (!map::FromGame(globals.data(), view.data(), &light)) return check(false, name + ": its constants make no map");
  const Vec to_sun = Read3(&view[2848]);  // View_DirectionalLightDirection
  const Vec way = {light.to_map[2][0], light.to_map[2][1], light.to_map[2][2]};
  std::printf("  the light's way against the View's sun: %.7f\n", Dot(way, to_sun));
  check(std::fabs(Dot(way, to_sun) + 1) < 1e-5, name + ": the light is another than the View's");
  Tiles tiles;
  memcpy(tiles.range, &globals[map::kTileRangeAt], sizeof(tiles.range));
  tiles.loaded = ReadArray<uint32_t>(dir / "loaded.bin");
  tiles.tiles = ReadArray<int32_t>(dir / "tiles.bin");
  tiles.depths = ReadArray<uint32_t>(dir / "depths.bin");
  tiles.ranges = ReadArray<float>(dir / "ranges.bin");
  Bound bound(gpu, tiles);
  bound.in.fade_from = -1;
  bound.in.fade_by = 1;
  ID3D12Resource* const copy = gpu.Uav(map::kSunMapEnd);
  map::Follower follower;
  float camera[3];
  memcpy(camera, &view[FF7RT_VIEW_WORLD_CAMERA_ORIGIN], sizeof(camera));
  bound.Copy(gpu, copy, follower, light, camera);
  size_t shaded = 0;
  const size_t unlike = Unlike(Copied(gpu, copy), tiles, follower.camera_block(), &shaded);
  std::printf("  the copy: %zu texels with something in the light's way, %zu unlike the game's reading\n", shaded,
              unlike);
  check(shaded > 100000 && unlike == 0, name + ": the copy is not what the game's map holds");

  // 6. Every other pixel's place, its normal by the depth round it, against the game's finished shadow.
  const int width = 1920, height = 1080;
  const std::vector<float> depth = ReadArray<float>(dir / "scene_depth.bin");  // (depth and stencil, 8 bytes)
  const std::vector<uint8_t> last = ReadFile(dir / "last.bin");
  if (depth.size() < size_t{width} * height * 2 || last.size() < size_t{width} * height * 4)
    return check(false, name + ": its pictures are not there");
  float back[4][4], rect[4], size[4];
  memcpy(back, &view[FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD], sizeof(back));
  memcpy(rect, &view[FF7RT_VIEW_RECT_MIN], sizeof(rect));
  memcpy(size, &view[FF7RT_VIEW_SIZE_AND_INV_SIZE], sizeof(size));
  const Vec eye = Read3(&view[FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN]);
  const auto place = [&](int x, int y, Vec* p) {
    const double z = depth[(static_cast<size_t>(y) * width + x) * 2];
    if (!(z > 0)) return false;
    const double clip[4] = {2 * (x + 0.5 - rect[0]) * size[2] - 1, 1 - 2 * (y + 0.5 - rect[1]) * size[3], z, 1};
    double h[4] = {};
    for (int c = 0; c < 4; ++c)
      for (int i = 0; i < 4; ++i) h[c] += clip[i] * back[i][c];
    *p = {h[0] / h[3], h[1] / h[3], h[2] / h[3]};
    return true;
  };
  std::vector<Point> points;
  std::vector<float> distance;
  std::vector<uint8_t> lit;
  for (int y = 1; y + 1 < height; y += 2)
    for (int x = 1; x + 1 < width; x += 2) {
      Vec p, l, r, u, d;
      if (!place(x, y, &p) || !place(x - 1, y, &l) || !place(x + 1, y, &r) || !place(x, y - 1, &u) ||
          !place(x, y + 1, &d))
        continue;
      const Vec a = Length(r - p) < Length(p - l) ? r - p : p - l, b = Length(d - p) < Length(p - u) ? d - p : p - u;
      Vec n = Unit(Cross(a, b));
      if (Dot(n, eye - p) < 0) n = n * -1;
      points.push_back({{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)},
                        {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)}});
      distance.push_back(static_cast<float>(Length(p - eye)));
      lit.push_back(last[(static_cast<size_t>(y) * width + x) * 4 + 2]);
    }
  const std::vector<float> everywhere = looker.At(copy, view, to_sun, points);
  bound.in.fade_from = 3650;  // this frame's cascades'
  bound.in.fade_by = 1.0f / 1350;
  bound.Copy(gpu, copy, follower, light, camera);
  double ms = 0;
  const std::vector<float> shade = looker.At(copy, view, to_sun, points, gbv ? nullptr : &ms);
  const float ends[] = {0, 1000, 3650, 5000, 10000, 20000, 1e9f};
  size_t far_dark = 0, far_found = 0;
  for (size_t i = 0; i + 1 < std::size(ends); ++i) {
    size_t all = 0, dark = 0, found = 0, wrong = 0, wrong_everywhere = 0;
    for (size_t k = 0; k < points.size(); ++k) {
      if (distance[k] < ends[i] || distance[k] >= ends[i + 1]) continue;
      ++all;
      dark += lit[k] < 128;
      found += lit[k] < 128 && everywhere[k] > 0.5f;
      wrong += lit[k] >= 128 && shade[k] > 0.5f;
      wrong_everywhere += lit[k] >= 128 && everywhere[k] > 0.5f;
    }
    if (ends[i] >= 5000) {
      far_dark += dark;
      far_found += found;
    }
    if (all < 1000) continue;
    const auto percent = [](size_t of, size_t whole) {
      return 100.0 * static_cast<double>(of) / static_cast<double>(std::max<size_t>(whole, 1));
    };
    std::printf(
        "  %5.1f-%5.1f m: %7zu pixels, %5.1f%% in shade at last, %5.1f%% of those by the copy; called dark but lit "
        "%.4f%% (with no fade %.4f%%)\n",
        ends[i] / 100, std::min(ends[i + 1], 1e5f) / 100, all, percent(dark, all), percent(found, dark),
        percent(wrong, all), percent(wrong_everywhere, all));
    // (Between 36.5 and 50 m the game goes from its cascades to this map by the depth in the view, ours by the
    // distance: toward the picture's sides ours is ahead.)
    const size_t most = ends[i] == 3650 ? all / 50 : all / 200;
    check(wrong <= most, name + ": the copy calls dark what the game has lit");
    check(ends[i + 1] > 3650 || wrong == 0, name + ": the copy counts where the game's cascades do");
  }
  check(far_dark < 1000 || far_found * 4 > far_dark, name + ": the copy knows little of the far shade");
  if (!gbv) {
    std::vector<map::Part> whole, frame;
    for (uint32_t l = 0; l < map::kSunMapLevels; ++l) {
      const int32_t x = (follower.camera_block()[0] >> (map::kSunMapCoarserLog2 * l)) - 32,
                    y = (follower.camera_block()[1] >> (map::kSunMapCoarserLog2 * l)) - 32;
      whole.push_back({l, x, y, map::kSunMapBlocks, map::kSunMapBlocks});
      frame.push_back({l, x, y, map::kSunMapBlocks, map::Follower::kRowsAFrame});
    }
    std::printf("  the whole copy %.3f ms, a still camera's frame %.3f ms; %zu places asked in %.3f ms\n",
                Milliseconds(gpu, 9, [&](ID3D12GraphicsCommandList* l) { bound.Record(l, copy, follower, whole); }),
                Milliseconds(gpu, 9, [&](ID3D12GraphicsCommandList* l) { bound.Record(l, copy, follower, frame); }),
                points.size(), ms);
  }
  copy->Release();
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  bool gbv = false;
  std::vector<std::filesystem::path> dirs;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    else dirs.emplace_back(argv[i]);
  }
  if (dirs.empty()) {
    std::printf("usage: sun_map_test <dxc folder> [<folder of a frame's buffers>...] [--gbv]\n");
    return 2;
  }
  ff7rt::test::Checks check;
  Gpu gpu;
  std::string error;
  if (!gpu.Init(gbv)) return 2;
  ff7r::Dxc dxc;
  if (!dxc.Initialize(dirs.data(), 1, &error) || !map::Initialize(gpu.device, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  Looker looker(gpu);
  if (!looker.ready()) return 2;
  MadeUp(gpu, looker, check);
  for (size_t i = 1; i < dirs.size(); ++i) {
    if (std::filesystem::exists(dirs[i] / "globals.bin")) Frame(gpu, looker, dxc, dirs[i], check, gbv);
    else std::printf("== %s: no longer there, left out\n", dirs[i].filename().string().c_str());
  }
  map::Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  check(errors == 0, std::to_string(errors) + " errors of the debug layer");
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
