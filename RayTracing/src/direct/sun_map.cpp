// SPDX-License-Identifier: MIT

#include "direct/sun_map.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kSunMapFill.h"

namespace ff7rt::sun_map {
namespace {

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_fill = nullptr;

struct Named {
  const char* name;
  uint32_t returns;  // D3D_RESOURCE_RETURN_TYPE
};
constexpr uint32_t kReturnsInt = 3, kReturnsUint = 4, kReturnsFloat = 5, kBuffer = 1;
constexpr Named kNames[kBuffers] = {
    {"StaticShadowLoadedTileData", kReturnsUint},
    {"StaticShadowDepthTileIndices", kReturnsInt},
    {"StaticShadowDepthTileData", kReturnsUint},
    {"StaticShadowDepthRanges", kReturnsFloat},
};

enum Param : UINT { kParamConstants = kBuffers, kParamOut };

// sun_map.hlsl's Constants.
struct Constants {
  float to_map[3][4];
  int32_t camera[2];
  float fade[2];
  int32_t range[4];
  int32_t first[2];
  uint32_t level, with_header;
};
static_assert(sizeof(Constants) == 24 * 4);

constexpr double kTexels = 1u << kSunMapTileLog2;  // a tile's side
constexpr double kTexelCm = 40;

int32_t FloorToInt(double x) {
  return static_cast<int32_t>(std::floor(x));
}

}  // namespace

bool Describe(const ff7r::Dxc& reflection, const void* code, size_t size, Bindings* out, std::string* why) {
  const char* names[kBuffers];
  for (uint32_t i = 0; i < kBuffers; ++i) names[i] = kNames[i].name;
  ff7r::ResourceInfo infos[kBuffers];
  if (!reflection.DescribeResources(code, size, names, kBuffers, infos)) {
    *why = "one of its map's buffers is not there";
    return false;
  }
  for (uint32_t i = 0; i < kBuffers; ++i) {
    if (infos[i].dimension != kBuffer || infos[i].return_type != kNames[i].returns) {
      *why = std::string(names[i]) + " is not as we know it (dimension " + std::to_string(infos[i].dimension) +
             ", type " + std::to_string(infos[i].return_type) + ")";
      return false;
    }
    out->buffers[i] = infos[i].binding;
  }
  const char* const constants[2] = {"ScreenToShadowMatrix", "StaticShadowDepthTileRange"};
  uint32_t at[2] = {};
  if (!reflection.FindConstants(code, size, "$Globals", constants, 2, &out->globals, at)) {
    *why = "its map's constants are not there";
    return false;
  }
  if (at[0] != kToShadowAt || at[1] != kTileRangeAt) {
    *why = "its map's constants are at +" + std::to_string(at[0]) + " and +" + std::to_string(at[1]);
    return false;
  }
  out->known = true;
  return true;
}

bool FromGame(const uint8_t globals[kGlobalsBytes], const uint8_t* view, Light* out) {
  float to_clip[4][4], to_shadow[4][4], pre[3];
  memcpy(to_clip, view + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP, sizeof(to_clip));
  memcpy(pre, view + FF7RT_VIEW_PRE_VIEW_TRANSLATION, sizeof(pre));
  memcpy(to_shadow, globals + kToShadowAt, sizeof(to_shadow));
  memcpy(out->range, globals + kTileRangeAt, sizeof(out->range));
  const int64_t wide = int64_t{out->range[2]} - out->range[0], high = int64_t{out->range[3]} - out->range[1];
  if (wide <= 0 || high <= 0 || wide * high > 1 << 24) return false;
  // The game's pass goes from a pixel: (x * depth, y * depth, depth, 1), its place in the view by its depth. That is
  // clip space's x, y and w, so the two matrices make one from translated world; its z has no part in it.
  double rows[4][3];
  for (int i = 0; i < 4; ++i)
    for (int c = 0; c < 3; ++c)
      rows[i][c] = double{to_clip[i][0]} * to_shadow[0][c] + double{to_clip[i][1]} * to_shadow[1][c] +
                   double{to_clip[i][3]} * to_shadow[2][c] + (i == 3 ? to_shadow[3][c] : 0.0f);
  for (int c = 0; c < 3; ++c) {
    const double scale = c < 2 ? kTexels : 1;
    double along = 0;
    for (int i = 0; i < 3; ++i) {
      out->to_map[c][i] = rows[i][c] * scale;
      along += double{pre[i]} * rows[i][c];
    }
    out->to_map[c][3] = (rows[3][c] + along) * scale;
    double length = 0;
    for (int i = 0; i < 3; ++i) length += out->to_map[c][i] * out->to_map[c][i];
    // (Not a number, too: no comparison holds.)
    if (!(std::fabs(std::sqrt(length) * (c < 2 ? kTexelCm : 1) - 1) < 1e-2) || !std::isfinite(out->to_map[c][3]))
      return false;
  }
  return true;
}

bool Same(const Light& a, const Light& b, const float place[3]) {
  if (memcmp(a.range, b.range, sizeof(a.range)) != 0) return false;
  constexpr double kRound = 1e5;  // cm
  for (int c = 0; c < 3; ++c) {
    double here = a.to_map[c][3] - b.to_map[c][3], most = 0;
    for (int i = 0; i < 3; ++i) {
      const double d = a.to_map[c][i] - b.to_map[c][i];
      here += d * place[i];
      most += std::fabs(d) * kRound;
    }
    if (!(std::fabs(here) + most < (c < 2 ? 0.25 : 10.0))) return false;  // texels; cm
  }
  return true;
}

const std::vector<Part>& Follower::Move(const Light& light, const float camera[3]) {
  parts_.clear();
  const bool same = known_ && Same(light_, light, camera);
  if (!same) light_ = light;
  double at[2];
  for (int c = 0; c < 2; ++c) {
    at[c] = light_.to_map[c][3];
    for (int i = 0; i < 3; ++i) at[c] += light_.to_map[c][i] * camera[i];
    if (!(std::fabs(at[c]) < 1e8)) {
      known_ = false;
      return parts_;
    }
  }
  const int32_t before[2] = {camera_[0], camera_[1]};
  for (int c = 0; c < 2; ++c) camera_[c] = FloorToInt(at[c] / kSunMapBlock);
  if (!same) ++begun_;
  known_ = true;
  constexpr int32_t kSide = static_cast<int32_t>(kSunMapBlocks);
  for (uint32_t level = 0; level < kSunMapLevels; ++level) {
    const uint32_t shift = kSunMapCoarserLog2 * level;
    const int32_t x = (camera_[0] >> shift) - kSide / 2, y = (camera_[1] >> shift) - kSide / 2;
    const int32_t dx = x - ((before[0] >> shift) - kSide / 2), dy = y - ((before[1] >> shift) - kSide / 2);
    if (!same || std::abs(dx) >= kSide || std::abs(dy) >= kSide) {
      parts_.push_back({level, x, y, kSunMapBlocks, kSunMapBlocks});
      continue;
    }
    if (dx != 0)
      parts_.push_back({level, dx > 0 ? x + kSide - dx : x, y, static_cast<uint32_t>(std::abs(dx)), kSunMapBlocks});
    if (dy != 0)
      parts_.push_back({level, x, dy > 0 ? y + kSide - dy : y, kSunMapBlocks, static_cast<uint32_t>(std::abs(dy))});
    parts_.push_back({level, x, y + static_cast<int32_t>(turn_ * kRowsAFrame), kSunMapBlocks, kRowsAFrame});
  }
  turn_ = (turn_ + 1) % kTurns;
  return parts_;
}

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  // The game's buffers, a table each (its descriptors: volatile), the constants, the sky's buffer.
  D3D12_DESCRIPTOR_RANGE1 ranges[kBuffers];
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < kBuffers; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 1,
                 i,
                 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    params.push_back(compute::RootTable(&ranges[i]));
  }
  params.push_back(compute::RootConstants(0, 99, sizeof(Constants) / 4));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  g_root = compute::MakeRootSignature(device, params, "the level's shadow map's", error);
  if (g_root == nullptr) return false;
  g_fill = compute::MakePipeline(device, g_root, kSunMapFill, sizeof(kSunMapFill), "the level's shadow map", error);
  return g_fill != nullptr;
}

void Shutdown() {
  compute::Release(g_fill);
  compute::Release(g_root);
  g_fill = nullptr;
  g_root = nullptr;
}

bool ready() {
  return g_fill != nullptr;
}

void Record(ID3D12GraphicsCommandList* list, const Inputs& in, const Follower& follower,
            const std::vector<Part>& parts) {
  if (g_fill == nullptr || parts.empty()) return;
  list->SetComputeRootSignature(g_root);
  for (UINT i = 0; i < kBuffers; ++i) list->SetComputeRootDescriptorTable(i, in.buffers[i]);
  list->SetComputeRootUnorderedAccessView(kParamOut, in.map);
  list->SetPipelineState(g_fill);
  Constants k = {};
  const Light& light = follower.light();
  for (int c = 0; c < 3; ++c)
    for (int i = 0; i < 4; ++i) k.to_map[c][i] = static_cast<float>(light.to_map[c][i]);
  memcpy(k.camera, follower.camera_block(), sizeof(k.camera));
  k.fade[0] = in.fade_from;
  k.fade[1] = in.fade_by;
  memcpy(k.range, light.range, sizeof(k.range));
  k.with_header = 1;
  for (const Part& part : parts) {
    k.first[0] = part.x;
    k.first[1] = part.y;
    k.level = part.level;
    list->SetComputeRoot32BitConstants(kParamConstants, sizeof(k) / 4, &k, 0);
    list->Dispatch(part.wide, part.high, 1);
    k.with_header = 0;
  }
}

}  // namespace ff7rt::sun_map
