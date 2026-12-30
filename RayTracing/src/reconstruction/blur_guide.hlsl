// DLSS Ray Reconstruction's guide for what the game blurs before it (src/reconstruction/blur_guide.hpp; NVIDIA's DLSS-RR Integration
// Guide, 3.4.13): per pixel, luminance(colour after the blurs - colour before them), 0 where they changed nothing,
// luminance(s) = (s.r + 2 s.g + s.b) / 4.
//
// Keep, before the game's first blur of a frame: its colour a pixel, one word, as the game's own R11G11B10_FLOAT would
// hold it (its motion blur writes that format). Guide, before Ray Reconstruction: the upscaler's input against it. A
// colour that no blur touched has then the same three numbers or, by how the GPU rounds, one next to them: exactly 0.
// SPDX-License-Identifier: MIT

cbuffer Constants : register(b0) {
  uint width;  // the upscaler's input's pixels
  uint height;
};

static const uint kNone = 0xFFFFFFFFu;  // (no colour is this: the largest number of a channel is 0x7BF)

uint3 Codes(float3 c) {
  return f32tof16(min(max(c, 0.0), 65000.0)) >> uint3(4, 4, 5);  // (a colour that is no number: 0)
}

float3 Colour(uint3 codes) {
  return f16tof32(codes << uint3(4, 4, 5));
}

float Luminance(float3 c) {
  return (c.r + 2.0 * c.g + c.b) * 0.25;
}

#ifdef KEEP

Texture2D<float4> Sharp : register(t0);
RWByteAddressBuffer Kept : register(u0);

[numthreads(8, 8, 1)]
void Keep(uint3 id : SV_DispatchThreadID) {
  if (id.x >= width || id.y >= height) return;
  uint w, h;
  Sharp.GetDimensions(w, h);
  uint kept = kNone;  // (another picture's, of another size)
  if (w == width && h == height) {
    const uint3 c = Codes(Sharp.Load(int3(id.xy, 0)).rgb);
    kept = c.r | c.g << 11 | c.b << 22;
  }
  Kept.Store((id.y * width + id.x) * 4, kept);
}

#else

Texture2D<float4> Blurred : register(t0);
ByteAddressBuffer Kept : register(t1);
RWTexture2D<float> Out : register(u0);

[numthreads(8, 8, 1)]
void Guide(uint3 id : SV_DispatchThreadID) {
  if (id.x >= width || id.y >= height) return;
  float guide = 0;
  const uint kept = Kept.Load((id.y * width + id.x) * 4);
  if (kept != kNone) {
    const uint3 before = uint3(kept & 0x7FF, kept >> 11 & 0x7FF, kept >> 22);
    const uint3 after = Codes(Blurred.Load(int3(id.xy, 0)).rgb);
    if (any(abs(int3(after) - int3(before)) > 1)) guide = Luminance(Colour(after)) - Luminance(Colour(before));
  }
  Out[id.xy] = guide;
}

#endif
