// The characters' and props' instances of a scene (stage 2 build 3 (2); capture_scene.cpp, RecordScene), recorded at
// the sun's draw and filled when its list is submitted (Manager::FillScene): the table, in the scene's table region of
// an upload buffer, is written then, with the blocks of the draw ring (each list's character and prop instances) of
// the lists submitted with the scene's view before it. Thread i copies the scene's i-th such instance, or writes an
// inactive one (no BLAS: DXR leaves it out) in a slot the table does not fill; the TLAS is built over every slot.
// Build 51: an instance that is the same as one before it in the scene (its BLAS, transform, InstanceID and mask) is
// written inactive and counted. The game draws a prop in its base pass and again in each shadow pass that sees it,
// and each draw placed the prop's instances again (the bar's capture 8760 with its shadow passes: 165 of 963), so a
// ray near such a prop went through every copy. A character drawn more than once is taken once already
// (capture_draws.cpp).
// SPDX-License-Identifier: MIT

ByteAddressBuffer Table : register(t0);    // uint4 {blocks, instances, 0, 0}, then per block {ring first, count, slot first, 0}
ByteAddressBuffer Ring : register(t1);     // the draw ring: 64 bytes an instance
RWByteAddressBuffer Descs : register(u0);  // the scenes' instances: 64 bytes each
RWByteAddressBuffer Work : register(u1);   // at copies_at: the copies left out (0xFFFFFFFF: not counted)

cbuffer Constants : register(b0) {
  uint first;      // the scene's first character and prop slot (its region's first instance + its environment's)
  uint slots;      // how many
  uint copies_at;  // the counter's byte offset in Work, or 0xFFFFFFFF
};

// Whether one of the scene's instances before its i-th (the blocks' slots rise in the table's order) is `mine`: the
// same BLAS (bytes 56-63, compared first), transform (0-47) and InstanceID and mask (48-51).
bool Before(uint i, uint blocks, uint4 mine[4]) {
  for (uint b = 0; b < blocks; ++b) {
    const uint4 e = Table.Load4(16 + b * 16);
    if (e.z >= i) return false;
    const uint n = min(e.y, i - e.z);
    for (uint k = 0; k < n; ++k) {
      const uint at = (e.x + k) * 64;
      if (any(Ring.Load2(at + 56) != mine[3].zw)) continue;
      if (all(Ring.Load4(at) == mine[0]) && all(Ring.Load4(at + 16) == mine[1]) &&
          all(Ring.Load4(at + 32) == mine[2]) && Ring.Load(at + 48) == mine[3].x)
        return true;
    }
  }
  return false;
}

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
        uint4 mine[4];
        [unroll] for (uint k = 0; k < 4; ++k) mine[k] = Ring.Load4(from + 16 * k);
        // An active instance (a mask, a BLAS) placed before as it is: left out.
        if ((mine[3].x >> 24) != 0 && any(mine[3].zw != 0) && Before(i, head.x, mine)) {
          if (copies_at != 0xFFFFFFFFu) Work.InterlockedAdd(copies_at, 1);
          break;
        }
        [unroll] for (uint k = 0; k < 4; ++k) Descs.Store4(at + 16 * k, mine[k]);
        return;
      }
    }
  }
  [unroll] for (uint k = 0; k < 4; ++k) Descs.Store4(at + 16 * k, uint4(0, 0, 0, 0));  // inactive: no BLAS
}
