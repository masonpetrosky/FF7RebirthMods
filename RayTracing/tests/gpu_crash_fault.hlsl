// tests/gpu_crash_test.cpp's fault on purpose: reads through a root view at a buffer freed before the dispatch.
// SPDX-License-Identifier: MIT

ByteAddressBuffer Freed : register(t0);
RWByteAddressBuffer Out : register(u0);

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  // One read a 4 KB page across the freed 16 MB, so that every page of it is touched.
  Out.Store((thread.x & 1023) * 4, Freed.Load(thread.x * 4096));
}
