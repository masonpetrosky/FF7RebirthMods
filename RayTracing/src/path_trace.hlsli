// The path tracer's core (docs/plan.md, stage 6, "The path tracer's first piece"; stage 7's path-traced mode builds on
// it), shared by the tests' references (tests/gi_reference.hlsl: Paths, Specular, Furnace):
//   - AddPathLight: the light arriving along a ray, as a path into our environment: the sun through a shadow ray and
//     the lamps (PATH_LAMPS) at each front-face hit, onward cosine-weighted with the hit's albedo, the sky at a miss,
//     ended inside geometry (an opaque back face) or after `max_hits` hits, Russian roulette from the third. Hits are
//     Lambert only: a hit's own specular needs materials stage 4 does not read (roughness, metallic).
//   - The game's surface as its ambient and reflection composite reads its G-buffer (Kalm 14568's DXIL; NPC Motion's
//     rr_guides.hlsl): roughness, metallic, F0; the game's environment BRDF (its fit of GGX's directional albedo E and
//     the Fresnel term, and the multiple-scattering compensation it multiplies in).
//   - GGX: the visible normals sampled (Heitz 2018, "Sampling the GGX Distribution of Visible Normals"), Smith's
//     height-correlated masking-shadowing, Schlick's Fresnel.
// Include after alpha.hlsli, albedo.hlsli, scene_rays.hlsli, surface_rays.hlsli, gi_light.hlsli and (PATH_LAMPS)
// lamps.hlsli; the includer's constants hold light_constants.hlsli's fields and its View cbuffer ViewRows.
// SPDX-License-Identifier: MIT

static const uint kPathMask = 0x02;  // InstanceMask bit of the environment alone (draws.hpp), as the probes'

// A ray into the environment alone, a masked surface's back taken as a front (two-sided foliage, as the probes'):
// whether it hit, and at a front face.
bool TracePath(RayDesc ray, inout RayQuery<RAY_FLAG_NONE> query, out bool front) {
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kPathMask, ray);
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  front = false;
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  front = query.CommittedTriangleFrontFace() || query.CommittedRayT() == masked_t;
  return true;
}

// The light arriving along the ray from `origin` (translated world; hits nearer than `start` cm the surface itself) in
// `direction`, times `weight`, added into `sum` bounce by bounce (added there, not returned, so the diffuse reference
// sums its paths in the order it always did).
void AddPathLight(float3 origin, float start, float3 direction, float3 weight, uint max_hits, float3 sky_color,
                  inout uint state, inout float3 sum) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  for (uint hits = 0; hits < max_hits; ++hits) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = start;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;
    bool front;
    if (!TracePath(ray, query, front)) {
      if (sky_on != 0) sum += weight * SkyShare(direction) * sky_color;
      break;
    }
    if (!front) break;  // inside geometry: no light
    const float3 hit_point = ray.Origin + ray.Direction * query.CommittedRayT();
    const float bias = normal_bias + normal_scale * length(hit_point - camera);
    float3 n, albedo;
    const float3 sun = HitSunOverPi(query, direction, hit_point, bias, kPathMask, n, albedo);
#if PATH_LAMPS
    bool marked = false;  // the probes' (lamps build 4); a path has no averaging to take it
    const float3 lamps =
        LampsOverPi(hit_point, n, bias, kPathMask, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, marked);
#else
    const float3 lamps = 0;
#endif
    sum += weight * albedo * (sun + lamps);
    weight *= albedo;
    if (hits >= 2) {  // Russian roulette from the third hit
      const float keep = min(max(max(weight.r, weight.g), weight.b), 0.95);
      if (!(Random(state) < keep)) break;
      weight /= keep;
    }
    // On, cosine-weighted off the hit's normal (its weight the albedo, taken above).
    const float u = Random(state), v = 2 * kPi * Random(state);
    float3 t, b;
    Basis(n, t, b);
    direction = normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * n);
    origin = hit_point + n * bias;
    start = 0;
  }
}

// --- The game's surface (its G-buffer as the composite decodes it) ---

static const uint kGamePreintegratedSkin = 3, kGameHair = 7, kGameEye = 9;  // shading models (G-buffer B's alpha)

// The roughness the composite shades with: G-buffer B's blue; skin's x 0.93655, hair's 0.48.
float GameRoughness(float gbuffer_b_blue, uint model) {
  if (model == kGamePreintegratedSkin) return gbuffer_b_blue * 0.93655;
  if (model == kGameHair) return 0.48;
  return gbuffer_b_blue;
}

// F0: the dielectric's from G-buffer A's alpha (clamp(s < 2/3 ? 0.06 s : 0.36 s - 0.2, 0, 0.16)), toward the base
// colour by the metallic (G-buffer B's red; none for eyes). The composite's wet and underwater variants (its View's
// WetnessIntensity and fog medium's IOR) are left out: off in the captures.
float3 GameF0(float gbuffer_a_alpha, float gbuffer_b_red, uint model, float3 base_color) {
  const float s = saturate(gbuffer_a_alpha);
  const float dielectric = max(0.0, min(s < 2.0 / 3.0 ? s * 0.06 : s * 0.36 - 0.2, 0.16));
  const float metallic = model == kGameEye ? 0.0 : gbuffer_b_red;
  return dielectric + metallic * (base_color - dielectric);
}

// The game's fit of GGX's single-scattering directional albedo with Fresnel 1 (E) and its Fresnel term (Bias): the
// split sum's DFG = F0 (E - Bias) + Bias. `nov` as the composite takes it: max(1e-5, |N.V|).
void GameDfgFit(float roughness, float nov, out float e, out float bias) {
  const float r = max(0.04, roughness);
  const float x = saturate((r * nov + 0.0266916) / (nov + 0.466495) * exp2(nov / r * log2(r)));
  e = max(1e-6, 1 - x);
  const float m = 1 - nov, m2 = m * m;
  bias = m2 * m2 * m * exp2(r * log2(2.36651 * exp2(r * 4.7703 * log2(nov)) + 0.0387332));
}

// The multiple-scattering compensation the game multiplies its specular by (Turquin 2019, "Practical
// multiple-scattering compensation for microfacet models"): 1 + F0 (1 - E) / E, E GGX's single-scattering directional
// albedo with Fresnel 1. The game takes E from its fit, which is up to 6% high at grazing angles (2026-11-23, against
// GgxAlbedoQuadrature); the reference takes the quadrature's.
float3 MultiScatterCompensation(float3 f0, float e) { return 1 + f0 * ((1 - e) / max(e, 1e-6)); }
float3 GameSpecularFactor(float3 f0, float roughness, float nov) {
  float e, bias;
  GameDfgFit(roughness, nov, e, bias);
  return saturate((1 + f0 * ((1 - e) / e)) * (f0 * (e - bias) + bias));
}

// --- GGX ---

// A visible normal of GGX with `alpha` (roughness squared) seen from `v` (the tangent frame: z the normal; v toward
// the eye, above the surface), for the random pair `u`.
float3 SampleGgxVndf(float3 v, float alpha, float2 u) {
  const float3 vh = normalize(float3(alpha * v.x, alpha * v.y, v.z));
  const float lensq = vh.x * vh.x + vh.y * vh.y;
  const float3 t1 = lensq > 0 ? float3(-vh.y, vh.x, 0) * rsqrt(lensq) : float3(1, 0, 0);
  const float3 t2 = cross(vh, t1);
  const float r = sqrt(u.x), phi = 2 * kPi * u.y;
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
      const float phi = 2 * kPi * (j + 0.5) / nphi;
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
  return a2 / (kPi * d * d);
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
