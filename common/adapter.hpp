// SPDX-License-Identifier: MIT
// The card a device runs on, and its video memory.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdint>

namespace ff7r {

// Asked of the system's own DXGI, as the dxgi.dll in the game's folder is ReShade; empty when it does not say.
inline Microsoft::WRL::ComPtr<IDXGIAdapter3> AdapterOf(ID3D12Device* device) {
  Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
  wchar_t path[MAX_PATH + 16] = {};
  const UINT length = GetSystemDirectoryW(path, MAX_PATH);
  if (device == nullptr || length == 0 || length >= MAX_PATH) return adapter;
  wcscpy_s(path + length, 16, L"\\dxgi.dll");
  const HMODULE dxgi = LoadLibraryW(path);  // stays loaded: the adapter's code is in it
  if (dxgi == nullptr) return adapter;
  using CreateFactory = HRESULT(WINAPI*)(UINT, REFIID, void**);
  const auto create = reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory2"));
  Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
  if (create != nullptr && SUCCEEDED(create(0, IID_PPV_ARGS(&factory))))
    factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter));
  return adapter;
}

// The card's own video memory in MB (cards of 16, 12 and 8 GB: 15922, 11994, 8188), 0 where unknown.
inline uint64_t CardMemoryMb(IDXGIAdapter3* adapter) {
  DXGI_ADAPTER_DESC1 desc = {};
  return adapter != nullptr && SUCCEEDED(adapter->GetDesc1(&desc)) ? desc.DedicatedVideoMemory >> 20 : 0;
}

}  // namespace ff7r
