// GPU resources for ray-traced water reflections (water_patch.hpp + water_reflect.hlsl):
//   WaterGbuf    (R16G16B16A16_FLOAT): world-space reflection vector R written by WaterGbufPS
//   WaterDepth   (R32_FLOAT):          water SV_Position.z written by WaterGbufPS
//   WaterReflect (ByteAddressBuffer):  half4(radiance, alpha) written by WaterReflectCS and read by WaterPatchPS at t0, space99
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "gi.hpp"

namespace ff7rt::water {

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// Ensure resources match `(width, height)` of the scene render target. False if allocation failed.
bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height);

// Transition WaterGbuf + WaterDepth -> RENDER_TARGET and clear WaterDepth to 0 (no water).
// Caller binds RTVs via RtvStart() (2 contiguous descriptors: [0]=WaterGbuf, [1]=WaterDepth) + game's DSV.
void BeginGbuf(ID3D12GraphicsCommandList* list);

// Transition WaterGbuf + WaterDepth -> NON_PIXEL_SHADER_RESOURCE, WaterReflect -> UNORDERED_ACCESS,
// dispatch WaterReflectCS on probes' root signature, then transition WaterReflect -> PIXEL_SHADER_RESOURCE
// and WaterGbuf/WaterDepth -> COMMON. Caller must restore the game's descriptor heaps afterward.
void RecordTrace(ID3D12GraphicsCommandList* list, const gi::LightInputs& base_in, bool emissive);

// Transition WaterReflect -> COMMON after the water draw completes.
void EndShade(ID3D12GraphicsCommandList* list);

D3D12_CPU_DESCRIPTOR_HANDLE RtvStart();
D3D12_GPU_VIRTUAL_ADDRESS ReflectVa();
uint32_t Width();
uint32_t Height();

}  // namespace ff7rt::water
