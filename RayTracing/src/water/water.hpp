// GPU resources for ray-traced water reflections (water_patch.hpp + water_reflect.hlsl):
//   WaterGbuf    (R16G16B16A16_FLOAT): world-space reflection vector R written by WaterGbufPS
//   WaterDepth   (R32_FLOAT):          water SV_Position.z written by WaterGbufPS
//   WaterReflect (ByteAddressBuffer):  16-byte header, then half4(light, status), packed hit and half2 fraction.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "common/gpu_markers.hpp"
#include "indirect/gi.hpp"

namespace ff7rt::water {

struct Target {
  ID3D12Resource* gbuf = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* reflect = nullptr;
  ID3D12Resource* materials = nullptr;
  uint32_t stamp = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE rtv_start = {};
  D3D12_GPU_DESCRIPTOR_HANDLE srv_start = {};
  uint32_t width = 0;
  uint32_t height = 0;
};

bool Initialize(ID3D12Device* device, std::string* error);
void Learn(ID3D12GraphicsCommandList* list, const gi::LightInputs& in);
void Tick();  // age materials once per game frame and collect completed recordings
void Shutdown();
bool ready();

// Ensure resources are at least `(width, height)` (high-water-mark, ring-buffered descriptors, deferred release).
bool EnsureSize(ff7r::gpu::MarkRecording& recording, ID3D12GraphicsCommandList* list, ID3D12Device* device,
                uint32_t width, uint32_t height, Target* out);

// Transition WaterGbuf + WaterDepth -> RENDER_TARGET and clear WaterDepth to 0 (no water).
// Caller binds RTVs via target.rtv_start (2 contiguous descriptors: [0]=WaterGbuf, [1]=WaterDepth) + game's DSV.
void BeginGbuf(ID3D12GraphicsCommandList* list, const Target& target);

// Transition WaterGbuf + WaterDepth -> NON_PIXEL_SHADER_RESOURCE, WaterReflect -> UNORDERED_ACCESS,
// dispatch WaterReflectCS on probes' root signature, then transition WaterReflect -> PIXEL_SHADER_RESOURCE
// and WaterGbuf/WaterDepth -> COMMON. Caller must restore the game's descriptor heaps afterward.
void RecordTrace(ID3D12GraphicsCommandList* list, const Target& target, const gi::LightInputs& base_in, bool emissive,
                 uint32_t detail_test = 0);

// Transition WaterReflect -> COMMON after the water draw completes.
void EndShade(ID3D12GraphicsCommandList* list, const Target& target);

}  // namespace ff7rt::water
