// GGX: the visible normals' sampling and its density, the normal distribution, Smith's shadowing, the BRDF and a
// sample's weight. Shared by the tests' path tracer (path_trace.hlsli) and the path-traced mode's indirect light
// (path_indirect.hlsl). And the lamps' gleam (lamps.hlsli).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_GGX_HLSLI
#define FF7RT_GGX_HLSLI

static const float kGgxPi = 3.14159265;

// A visible normal of GGX with `alpha` (roughness squared) seen from `v` (the tangent frame: z the normal; v toward
// the eye, above the surface), for the random pair `u`.
float3 SampleGgxVndf(float3 v, float alpha, float2 u) {
  const float3 vh = normalize(float3(alpha * v.x, alpha * v.y, v.z));
  const float lensq = vh.x * vh.x + vh.y * vh.y;
  const float3 t1 = lensq > 0 ? float3(-vh.y, vh.x, 0) * rsqrt(lensq) : float3(1, 0, 0);
  const float3 t2 = cross(vh, t1);
  const float r = sqrt(u.x), phi = 2 * kGgxPi * u.y;
  const float p1 = r * cos(phi);
  const float s = 0.5 * (1 + vh.z);
  const float p2 = (1 - s) * sqrt(max(0.0, 1 - p1 * p1)) + s * r * sin(phi);
  const float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1 - p1 * p1 - p2 * p2)) * vh;
  return normalize(float3(alpha * nh.x, alpha * nh.y, max(1e-6, nh.z)));
}

// Smith's Lambda for GGX at a direction `cos_theta` from the normal.
float SmithLambda(float cos_theta, float alpha) {
  const float c2 = max(cos_theta * cos_theta, 1e-8);
  return (sqrt(1 + alpha * alpha * (1 - c2) / c2) - 1) * 0.5;
}

// GGX's single-scattering directional albedo with Fresnel 1 (E: the integral of D G2 / (4 N.V) over the light
// directions above the surface), by a midpoint quadrature over the half vector: `nx` steps of the NDF's own
// distribution in theta (tan^2 = alpha^2 x / (1 - x)) by `nphi` in phi. 2048 x 256 is within 0.5% of a fine
// quadrature over roughness 0.02-1 and N.V 0.02-1.
float GgxAlbedoQuadrature(float alpha, float nov, uint nx, uint nphi) {
  const float3 v = float3(sqrt(max(0.0, 1 - nov * nov)), 0, nov);
  const float lv = SmithLambda(nov, alpha);
  float sum = 0;
  for (uint i = 0; i < nx; ++i) {
    const float x = (i + 0.5) / nx;
    const float c = rsqrt(1 + alpha * alpha * x / (1 - x)), s = sqrt(max(0.0, 1 - c * c));
    for (uint j = 0; j < nphi; ++j) {
      const float phi = 2 * kGgxPi * (j + 0.5) / nphi;
      const float3 h = float3(s * cos(phi), s * sin(phi), c);
      const float voh = dot(v, h), lz = 2 * voh * c - nov;
      if (lz > 0 && voh > 0) sum += voh / ((1 + lv + SmithLambda(lz, alpha)) * nov * c);
    }
  }
  return sum / (float(nx) * nphi);
}

// GGX's normal distribution at N.H.
float GgxD(float noh, float alpha) {
  const float a2 = alpha * alpha, d = noh * noh * (a2 - 1) + 1;
  return a2 / (kGgxPi * d * d);
}

// The visible-normal sample's pdf over the light directions: D(H) G1(V) / (4 N.V) (Heitz 2018 with the reflection's
// Jacobian 1 / (4 V.H)).
float GgxVndfPdf(float noh, float nov, float alpha) {
  return GgxD(noh, alpha) / ((1 + SmithLambda(nov, alpha)) * 4 * nov);
}

// The BRDF x cos for a light direction: F(V.H) D(H) G2(V, L) / (4 N.V).
float3 GgxBrdfCos(float3 f0, float alpha, float nov, float nol, float noh, float voh) {
  const float m = 1 - saturate(voh), m2 = m * m;
  const float3 fresnel = f0 + (1 - f0) * (m2 * m2 * m);
  const float g2 = 1 / (1 + SmithLambda(nov, alpha) + SmithLambda(nol, alpha));
  return fresnel * (GgxD(noh, alpha) * g2 / (4 * nov));
}

// A visible-normal sample's weight, the BRDF x cos / pdf: F(V.H) G2(V, L) / G1(V).
float3 GgxSampleWeight(float3 f0, float alpha, float nov, float nol, float voh) {
  const float lv = SmithLambda(nov, alpha), ll = SmithLambda(nol, alpha);
  const float m = 1 - saturate(voh), m2 = m * m;
  const float3 fresnel = f0 + (1 - f0) * (m2 * m2 * m);
  return fresnel * ((1 + lv) / (1 + lv + ll));
}

#endif
