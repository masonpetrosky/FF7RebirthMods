// What the offline tests measure with: half floats, percentiles and the time a list's work takes.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "gpu.hpp"
#include "gpu/compute.hpp"

namespace ff7rt::test {

inline float Half(const uint8_t* p) {
  uint16_t h;
  memcpy(&h, p, 2);
  const uint32_t e = (h >> 10) & 31, m = h & 1023;
  const float v = e == 0    ? std::ldexp(static_cast<float>(m), -24)
                  : e == 31 ? INFINITY
                            : std::ldexp(static_cast<float>(m | 1024), static_cast<int>(e) - 25);
  return (h & 0x8000) != 0 ? -v : v;
}

inline float Percentile(std::vector<float> v, double p) {
  if (v.empty()) return 0;
  const size_t i = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i), v.end());
  return v[i];
}

// The milliseconds a list's recorded work takes, the median of a few runs.
class Timer {
 public:
  explicit Timer(Gpu& gpu) : gpu_(gpu) {
    D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap_));
    readback_ = compute::MakeBuffer(gpu.device, D3D12_HEAP_TYPE_READBACK, 256, D3D12_RESOURCE_FLAG_NONE,
                                    D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.queue()->GetTimestampFrequency(&frequency_);
  }
  template <typename Record>
  double Median(int runs, Record&& record) {
    std::vector<float> ms;
    for (int i = 0; i < runs; ++i) {
      gpu_.Run([&](ID3D12GraphicsCommandList* list) {
        list->EndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        record(list);
        compute::UavBarrier(list);
        list->EndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(heap_, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback_, 0);
      });
      void* p = nullptr;
      uint64_t t[2] = {};
      if (SUCCEEDED(readback_->Map(0, nullptr, &p))) {
        memcpy(t, p, sizeof(t));
        readback_->Unmap(0, nullptr);
      }
      ms.push_back(static_cast<float>(static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(frequency_)));
    }
    return Percentile(ms, 0.5);
  }

 private:
  Gpu& gpu_;
  ID3D12QueryHeap* heap_ = nullptr;
  ID3D12Resource* readback_ = nullptr;
  UINT64 frequency_ = 1;
};

}  // namespace ff7rt::test
