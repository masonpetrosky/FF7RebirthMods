// Optional frame boundaries for PIX and Nsight Graphics in headless tests.
// SPDX-License-Identifier: MIT

#pragma once

#include <dxgi1_4.h>
#include <wrl/client.h>

#include "gpu.hpp"

namespace ff7rt::test {

// Present to a hidden window. Capture the work between the first and second presents.
// The tools capture this queue's commands and resources. The back buffer has no useful image.
class CaptureFrame {
 public:
  CaptureFrame() = default;
  CaptureFrame(const CaptureFrame&) = delete;
  CaptureFrame& operator=(const CaptureFrame&) = delete;
  ~CaptureFrame() {
    chain_.Reset();
    if (window_) DestroyWindow(window_);
  }

  bool Begin(Gpu& gpu) {
    window_ = CreateWindowExW(0, L"STATIC", L"DXR capture", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    if (!window_) return false;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = 640;
    desc.Height = 480;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    return SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
           SUCCEEDED(factory->CreateSwapChainForHwnd(gpu.queue(), window_, &desc, nullptr, nullptr, &chain_)) &&
           SUCCEEDED(chain_->Present(0, 0));
  }

  bool End() { return chain_ && SUCCEEDED(chain_->Present(0, 0)); }

 private:
  HWND window_ = nullptr;
  Microsoft::WRL::ComPtr<IDXGISwapChain1> chain_;
};

}  // namespace ff7rt::test
