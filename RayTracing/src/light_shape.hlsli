// The shape of the light round a probe: how much there is, which side it comes from and how narrow the bright place there
// is (docs/recon.md, "The light round a character").
//
// A probe keeps the light on a surface facing each way, over the whole half sphere before it. That is all a wall's
// diffuse light asks for, but in a leather boot or a strand of hair a window is a highlight, much narrower than that.
// The cosine such a surface sees by passes the light's mean, first and second order on in known shares (1, 2/3 and 1/4),
// so the light's own are read back off the 36 texels. The three say that so much of the light is even, so much comes
// from over there, and how wide that is: a lobe over an even light. What a rough surface or a strand shows of those two
// has a closed form, so characters get their shine with no rays of their own and no noise: skin's reflection and hair's
// go to Ray Reconstruction as they are, and what noise it finds there it turns into patches.
//
// Against brute force, for a bright spot over an even light, a sky over a ground and both: 0.3 stops off for roughness
// 0.38 to 0.8 and for strands, where the light over the half sphere, as shown before, was 0.7 and 1.1 off
// (tests/light_shape.hpp).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_LIGHT_SHAPE_HLSLI
#define FF7RT_LIGHT_SHAPE_HLSLI

// Each of the four a light of its own: red, green, blue, and what of the whole did not begin as the day's (TexelLight).
struct LightShape {
  float4 mean;     // the light from all round, its mean (nits)
  float4 x, y, z;  // toward its middle, the longer the more of it comes from one side: 0 even, 1 one point
  float4 second;   // its second order about that line: 0 even, 1 one point
};

// --- From a probe's texels.

struct ShapeSums {
  float4 mean, x, y, z, xy, yz, xz, zz, xx;
};

// The weight of a texel facing `d`. (The first order comes out exact with any weights as even as the texels are, the
// mean within 2% and the second within 7% with these: least squares over point lights gave the powers and scales.)
static const float kShapeWeights = 47.4004;  // the 36 weights' sum
float ShapeWeight(float3 d) { return pow(abs(d.x) + abs(d.y) + abs(d.z), 0.75) / kShapeWeights; }
void ShapeAdd(inout ShapeSums s, float3 d, float4 light) {
  const float4 e = light * ShapeWeight(d);
  s.mean += e;
  s.x += e * d.x;
  s.y += e * d.y;
  s.z += e * d.z;
  s.xy += e * (d.x * d.y);
  s.yz += e * (d.y * d.z);
  s.xz += e * (d.x * d.z);
  s.zz += e * (3 * d.z * d.z - 1);
  s.xx += e * (d.x * d.x - d.y * d.y);
}

LightShape ShapeOf(ShapeSums s) {
  LightShape l;
  l.mean = max(s.mean, 0);
  const float4 per = 1 / max(l.mean, 1e-9);
  l.x = 1.4970 * per * s.x;
  l.y = 1.4970 * per * s.y;
  l.z = 1.5061 * per * s.z;
  const float4 to = 1 / max(sqrt(l.x * l.x + l.y * l.y + l.z * l.z), 1e-6);
  const float4 x = l.x * to, y = l.y * to, z = l.z * to;
  l.second = per * (3 * (4.6488 * x * y * s.xy + 4.4318 * (y * z * s.yz + x * z * s.xz)) +
                    0.25 * 3.4715 * (3 * z * z - 1) * s.zz + 0.75 * 3.3306 * (x * x - y * y) * s.xx);
  return l;
}

// --- Between probes.

// By the square roots, as their light is (CascadeIrradiance). Two probes a metre apart see one window in two directions,
// and between them it is as narrow as from either: so the lengths are averaged, and the directions apart from them.
// Where those lead away from each other there is no such window, and the light is the more even for it.
struct ShapeBlend {
  LightShape sum;  // (mean: its root)
  float4 length;
  float weights;
};

float4 ShapeLength(LightShape l) { return sqrt(l.x * l.x + l.y * l.y + l.z * l.z); }

void BlendShape(inout ShapeBlend b, LightShape l, float weight) {
  const float4 w = weight * sqrt(l.mean);
  b.sum.mean += w;
  b.sum.x += w * l.x;
  b.sum.y += w * l.y;
  b.sum.z += w * l.z;
  b.sum.second += w * l.second;
  b.length += w * ShapeLength(l);
  b.weights += weight;
}

LightShape BlendedShape(ShapeBlend b) {
  // Over the weights first: of probes that all see the place badly they are tiny, far under the floors below.
  const float over = 1 / b.weights;
  LightShape l;
  l.mean = b.sum.mean * over;  // (its root, still)
  l.x = b.sum.x * over;
  l.y = b.sum.y * over;
  l.z = b.sum.z * over;
  const float4 lengths = b.length * over, apart = ShapeLength(l), per = 1 / max(l.mean, 1e-9);
  const float4 agree = saturate(apart / max(lengths, 1e-9)), kept = agree * (2 - agree);
  const float4 to = lengths * per * kept / max(apart, 1e-9);
  l.x *= to;
  l.y *= to;
  l.z *= to;
  l.second = b.sum.second * over * per * kept;
  l.mean *= l.mean;
  return l;
}

// --- As a lobe over an even light.

// A lobe is exp(k (cos - 1)) about its middle. Its mean cosine, and the k of a mean cosine (within 5%). Blurred by
// another lobe its mean cosine is the product of the two.
float4 LobeCosine(float4 k) {
  k = clamp(k, 0.02, 80);
  return 1 / tanh(k) - 1 / k;
}
float4 LobeOf(float4 cosine) {
  const float4 c = min(cosine, 0.98), c2 = c * c;
  return max(c * (3 - c2) / (1 - c2), 0.02);
}
// Its second order, the mean of 1.5 cos^2 - 0.5 (a product of the two as well).
float4 LobeSecond(float4 k) { return 1 - 3 * LobeCosine(k) / clamp(k, 0.02, 80); }
// Its light toward a direction with cosine `c` to its middle, over its mean from all round.
float4 LobeLight(float4 k, float4 c) { return 2 * k / (1 - exp(-2 * k)) * exp(k * (c - 1)); }

// The lobe's k, and the share of the light that is in it. The second order against the first tells how narrow it is; no
// wider than the first alone would have it. A sky over a dark ground has a first order and no second: that is no lobe
// at all, and the plain series of the three is the closer there. `lobe`: how much of the one, and the rest the other.
struct LobeShape {
  float4 k, share, lobe;
};
LobeShape LobeIn(LightShape l) {
  const float4 first = min(ShapeLength(l), 0.98), q = clamp(l.second / max(first, 1e-4), 0.0, 0.97);
  const float4 widest = LobeOf(first);
  LobeShape s;
  s.k = max(q * (4.98414 + q * (q * 1.57160 - 4.55281)) / (1 - q), widest);
  s.share = min(first / LobeCosine(s.k), 1);
  s.lobe = 0.5 + 0.5 * saturate(l.second / max(LobeSecond(widest), 1e-3));
  return s;
}

// The cosine between `d` and the light's middle.
float4 ShapeToward(LightShape l, float3 d) { return (l.x * d.x + l.y * d.y + l.z * d.z) / max(ShapeLength(l), 1e-6); }

// The light on a surface facing `d`, as a probe's texel has it.
float4 ShapeOnSurface(LightShape l, float3 d) {
  const float4 c = ShapeToward(l, d);
  return max(l.mean * (1 + 2 * ShapeLength(l) * c + 1.25 * l.second * (1.5 * c * c - 0.5)), 0);
}

// --- Through a surface's lobe.

// GGX's lobe over the directions the light comes from, as the game's factor weighs them: its middle and its mean cosine
// about that (fits over roughness 0.3 to 1: within 0.025, and 4 degrees).
void GgxLobe(float roughness, float3 n, float3 v, out float3 middle, out float cosine) {
  const float r = clamp(roughness, 0.3, 1.0), r2 = r * r, r3 = r2 * r, r4 = r2 * r2, nov = saturate(dot(n, v));
  cosine = 1 - (-0.33 * r2 + 1.7041 * r3 - 0.9421 * r4 + nov * (0.9281 * r2 - 1.0871 * r3 + 0.0995 * r4));
  const float to_n = 1.6113 * r2 - 1.731 * r3 + 0.6236 * r4 + nov * (-3.6343 * r2 + 7.9319 * r3 - 3.7658 * r4);
  middle = normalize(lerp(2 * dot(n, v) * n - v, n, to_n));
}

float4 LightThroughLobe(LightShape l, float3 middle, float cosine) {
  const LobeShape s = LobeIn(l);
  const float4 c = ShapeToward(l, middle);
  const float4 lobe = 1 - s.share + s.share * LobeLight(LobeOf(LobeCosine(s.k) * cosine), c);
  const float4 series =
      1 + 3 * cosine * ShapeLength(l) * c + 5 * LobeSecond(LobeOf(cosine)) * l.second * (1.5 * c * c - 0.5);
  return l.mean * lerp(max(series, 0), lobe, s.lobe);
}

// --- Off a strand.

// exp(-x) I0(x), the mean of exp(x (cos a - 1)) round a circle (within 0.6%).
float4 RoundCircle(float4 x) {
  const float4 q = x * x;
  return 0.5 * (1 + exp(-2 * x)) * pow(1 + 0.25 * q, -0.25) * ((1 + 0.24273 * q) / (1 + 0.43023 * q));
}

// A strand along `t` (either way) reflects to `v` from a cone round itself. Its cuticle blurs that along the strand by
// about 12 degrees, as the game's highlight on it. Round the strand it is nearly even: what the strand turns away toward
// its edges, Fresnel's reflection makes up for. But half of that round is inside the head, which `out` leads away from.
// So a light on the other side of the head gives nothing and one on this side twice as much; an even light, itself.
static const float kStrandCosine = 0.9583, kStrandSecond = 0.8802;  // (a lobe of k 24)
float4 LightOffStrand(LightShape l, float3 t, float3 v, float3 out_of_head) {
  const LobeShape s = LobeIn(l);
  const float4 k = LobeOf(LobeCosine(s.k) * kStrandCosine);
  const float tv = dot(t, v), side = sqrt(max(1 - tv * tv, 0.0));
  const float4 along = ShapeToward(l, t), across = sqrt(max(1 - along * along, 0));
  const float4 outward = (ShapeToward(l, out_of_head) - along * dot(t, out_of_head)) / max(across, 1e-3);
  // The cone's direction on the light's own side has the cosine a + b to it, and round the cone a + b cos.
  const float4 a = -tv * along, b = side * across, x = k * b, seen = 2 / (1 + exp(-1.7 * sqrt(x) * outward));
  const float4 lobe = 1 - s.share + s.share * LobeLight(k, a + b) * RoundCircle(x) * seen;
  const float4 half_round = b * outward * 0.63662, squares = a * (a + 2 * half_round) + 0.5 * b * b;
  const float4 series = 1 + 3 * kStrandCosine * ShapeLength(l) * (a + half_round) +
                        5 * kStrandSecond * l.second * (1.5 * squares - 0.5);
  return l.mean * lerp(max(series, 0), lobe, s.lobe);
}

#endif
