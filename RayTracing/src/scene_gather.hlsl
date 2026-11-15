// The characters' and props' instances of a scene (stage 2 build 3 (2); capture_scene.cpp, RecordScene), recorded at
// the sun's draw and filled when its list is submitted (Manager::FillScene): the table, in the scene's table region of
// an upload buffer, is written then, with the blocks of the draw ring (each list's character and prop instances) of
// the lists submitted with the scene's view before it. Thread i copies the scene's i-th such instance, or writes an
// inactive one (no BLAS: DXR leaves it out) in a slot the table does not fill; the TLAS is built over every slot.
// SPDX-License-Identifier: MIT

ByteAddressBuffer Table : register(t0);    // uint4 {blocks, instances, 0, 0}, then per block {ring first, count, slot first, 0}
ByteAddressBuffer Ring : register(t1);     // the draw ring: 64 bytes an instance
RWByteAddressBuffer Descs : register(u0);  // the scenes' instances: 64 bytes each

cbuffer Constants : register(b0) {
  uint first;  // the scene's first character and prop slot (its region's first instance + its environment's)
  uint slots;  // how many
};

[numthreads(64, 1, 1)] void Gather(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x;
  if (i >= slots) return;
  const uint2 head = Table.Load2(0);
  const uint at = (first + i) * 64;
  if (i < head.y) {
    for (uint b = 0; b < head.x; ++b) {
      const uint4 e = Table.Load4(16 + b * 16);
      if (i - e.z < e.y) {  // e.z <= i < e.z + e.y (unsigned)
        const uint from = (e.x + i - e.z) * 64;
        [unroll] for (uint k = 0; k < 4; ++k) Descs.Store4(at + 16 * k, Ring.Load4(from + 16 * k));
        return;
      }
    }
  }
  [unroll] for (uint k = 0; k < 4; ++k) Descs.Store4(at + 16 * k, uint4(0, 0, 0, 0));  // inactive: no BLAS
}
