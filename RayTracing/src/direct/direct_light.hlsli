// The game's direct light, ours (docs/plan.md, stage 7, build 66): a light's radiance toward the camera at a pixel as
// the game's deferred light pixel shaders compute it from the G-buffer and the light's DeferredLightUniforms (9367's
// 5101 the lamps, 165072 the lamps with a light texture, 165067 the sun; Unreal 4.26's deferred light as Square Enix
// changed it, transcribed from their DXIL: docs/recon.md, "The game's light shaders"). tools/direct_light.py is the
// same in numpy and checks it against the game's own light draws (every shading model within 0.5% at the median).
//   - A lamp: window saturate(1 - (d^2 r^-2)^2)^2 (none inside the source sphere), a spot's saturate((L.Direction -
//     x) y)^2, falloff 1 / max(1, d^2), N.L wrapped over the source's horizon; its light texture (165072), when it has
//     one, multiplies its colour (GameLightTextureUv). The sun: its direction, no falloff, its source radius the sine
//     of its disc's angular radius.
//   - The shading models: default lit and subsurface profile (GGX toward the source sphere, Schlick with F90 =
//     min(1, 50 mean F0) and the thin-film table, the multiple-scattering factor, the diffuse x (1 - the specular's
//     mean albedo), a part of it lit from every direction (G-buffer D's blue)); skin (two GGX lobes); the eye (its
//     cornea and the refracted iris); hair (an anisotropic lobe, a transmission and a scattering lobe); cloth (sheen).
//     Every other shading model takes no light.
//   - The micro-shadows the AO gives (the screen-space AO with G-buffer C's alpha) are min()'d with the shadow.
// The includer defines, before including, the thin-film table's bilinear sample at uv (the game's
// View_ThinFilmTableTexture, 32 x 32, clamped):
//   float3 GameThinFilm(float2 uv);
// What the game computes in screen space is the caller's: the eye's contact shadow (8 steps through the closest HZB
// toward the light: EyeContactShadow in direct_light.hlsl) and the wetness (View_WetnessIntensity, the fog context's
// MediumIOR: 0 in every capture).
// Includes game_surface.hlsli (the shading models' ids, F0, the DFG fit). A light's uniforms as the game binds them (112 bytes, 7 rows):
//   [0] DistanceFadeMAD.xy, LightContextBitField (uint), pad   [1] Position (world), InvRadius
//   [2] Color, -   [3] Direction (a spot's and the sun's: toward the light), -   [4] Tangent, -
//   [5] SpotAngles (x the outer cosine, -2 a point light; y 1 / (cos inner - cos outer))   [6] SourceRadius, -
// SPDX-License-Identifier: MIT

#ifndef FF7RT_DIRECT_LIGHT_HLSLI
#define FF7RT_DIRECT_LIGHT_HLSLI

#include "lighting/light_origin.hlsli"

#include "lighting/game_surface.hlsli"

static const float kDirectInvPi = 0.318309873;
static const float3 kDirectLum = float3(0.212599993, 0.715200007, 0.0722000003);

float DirectPow5(float x) { return (x * x) * (x * x) * x; }

// A pixel as the light shaders read it (the transcription's 1.3).
struct GameSurface {
  float3 n, ne, v;      // the normal (G-buffer A), G-buffer E's normal (the eye's iris), toward the camera
  float4 gb, gc, gd;    // G-buffer B; C (linear rgb, its alpha the material's AO); D
  uint model;           // G-buffer B's alpha, low four bits
  bool body;            // a character's skin, eyes or strands (surface_rays.hlsli, BodyPixel)
  float wet;            // 0 dry, 1 wet (G-buffer E's alpha's high nibble where the View has wetness)
  float3 f0, diffuse_color;
  float aoc, sqrt_one_minus_ao;          // the AO the micro-shadows take
  float eye_sqrt_one_minus_ao;           // the eye's: (AO, AO^2) for (AO, G-buffer AO)
  float contact;                         // the eye's contact shadow (1 lit)
};

void GameAoTerms(float ssao, float gao, out float aoc, out float sqrt_one_minus_ao) {
  const float p = ssao * gao, m = min(ssao, gao);
  const float w = 1 - DirectPow5((p + 1) - m);
  aoc = DirectPow5(w) * (p - m) + m;
  sqrt_one_minus_ao = sqrt(max(0.0, (1 - m) - DirectPow5(w) * (p - m)));
}

// `ga`..`ge` the G-buffer as loaded (C through its sRGB view: linear rgb), `v` toward the camera, `ssao` the
// screen-space AO (1 for none), `wet` the View's wetness (0 in every capture), `contact` the eye's contact shadow.
GameSurface MakeGameSurface(float4 ga, float4 gb, float4 gc, float4 gd, float4 ge, float3 v, float ssao, float wet,
                            float contact) {
  GameSurface s;
  s.n = normalize(ga.xyz * 2 - 1);
  s.ne = normalize(ge.xyz * 2 - 1);
  s.v = v;
  s.gb = gb;
  s.gc = gc;
  s.gd = gd;
  s.model = uint(round(gb.a * 255)) & 15u;
  s.body = IsBody(s.model);
  s.wet = wet;
  const bool eye = s.model == kGameEye;
  const float metallic = GameMetallic(gb.r, s.model), gao = eye ? 1.0 : gc.a;
  const float3 spec_color = GameF0(ga.a, gb.r, s.model, gc.rgb);
  const float3 wet_f0 = pow(max(0.0, spec_color - 0.0199999996) * 1.02040815, 1.39999998);
  s.f0 = (wet_f0 - spec_color) * wet + spec_color;
  const bool white = eye || s.model == kGameSubsurfaceProfile || s.model == kGamePreintegratedSkin;
  s.diffuse_color = (1 - metallic) * (white ? float3(1, 1, 1) : gc.rgb);
  GameAoTerms(ssao, gao, s.aoc, s.sqrt_one_minus_ao);
  float eye_aoc;
  GameAoTerms(ssao, ssao * ssao, eye_aoc, s.eye_sqrt_one_minus_ao);
  s.contact = contact;
  return s;
}

// --- What the shading models share (the transcription's 1.8) ---

// SphereHorizonCosWrap's Hermite form where the source's horizon cuts N.L, then max(0, .).
float GameWrapNoL(float nol, float source_radius, float falloff) {
  if (source_radius > 0) {
    const float sin_a = sqrt(saturate(source_radius * source_radius * falloff));
    if (sin_a > max(9.99999975e-06, nol)) {
      const float w = max(-sin_a, nol) + sin_a;
      nol = w * w * (0.25 / sin_a);
    }
  }
  return max(0.0, nol);
}

// SphereMaxNoH without the Newton step: N.H, max(1e-5, V.H), max(1e-5, |N.V|).
void GameSphereMaxNoH(float nol, float nov, float vol, float sin_alpha, out float noh, out float vohc,
                      out float novc) {
  float nolc = nol, volc = vol;
  bool snap = false;
  if (sin_alpha > 0) {
    const float cos_a = sqrt(max(0.0, 1 - sin_alpha * sin_alpha));
    const float rol = nol * 2 * nov - vol;
    if (!(rol >= cos_a)) {
      const float r_inv = rsqrt(max(9.99999975e-06, 1 - rol * rol)) * sin_alpha;
      nolc = r_inv * (nov - rol * nol) + cos_a * nol;
      volc = r_inv * ((nov * nov * 2 - 1) - rol * vol) + cos_a * vol;
    } else {
      snap = true;
    }
  }
  float voh;
  if (snap) {
    noh = 1;
    voh = abs(nov);
  } else {
    const float inv_len_h = rsqrt(max(9.99999975e-06, volc * 2 + 2));
    noh = saturate(inv_len_h * (nolc + nov));
    voh = min(inv_len_h * (volc + 1), 1.0);
  }
  vohc = max(9.99999975e-06, voh);
  novc = max(9.99999975e-06, abs(nov));
}

float GameEnergy(float a, float a2, float sin_alpha, float vohc) {
  return sin_alpha > 0 ? 1 / ((sin_alpha * 0.25) * (sin_alpha + a * 3.0) * (1 / vohc) + a2) * a2 : 1;
}

float GameKr(float r) { return saturate(1 - DirectPow5(1 - saturate(r * 3.5 - 0.5))); }
float GameSpecMs(float nol, float novc, float sq, float kr) {
  const float x = saturate(nol / max(0.00100000005, pow(1 - novc, 4) * sq * kr));
  return x * x;
}
float GameDiffMs(float nol, float sq) {
  const float x = saturate(nol / max(0.00100000005, sq));
  return x * x;
}

// --- The shading models (the transcription's 1.9-1.14), per unit of the light's colour x mask ---

void GameDefaultLitTerms(GameSurface s, float3 l, float falloff, float inv_dist, float sr, float shadow,
                         out float3 diffuse, out float3 specular) {
  const float r = max(0.0399999991, s.gb.b), a = r * r, a2 = a * a;
  const float nol_raw = dot(s.n, l), nol = GameWrapNoL(nol_raw, sr, falloff);
  const float sin_alpha = saturate(((1 - a) * sr) * inv_dist);
  float noh, vohc, novc;
  GameSphereMaxNoH(nol_raw, dot(s.n, s.v), dot(s.v, l), sin_alpha, noh, vohc, novc);
  const float energy = GameEnergy(a, a2, sin_alpha, vohc);
  const float d = (noh * noh) * (a2 - 1) + 1;
  const float vis = 0.5 / (a * ((novc + nol) - (nol * 2) * novc) + (nol * 2) * novc);
  const float tf_strength = (saturate(s.gd.r * 128.0) * 2.5) * saturate(s.gd.g);
  const float3 tf = tf_strength > 0 ? GameThinFilm(float2(vohc, s.gd.r)) - 0.5 : 0;
  const float fc = DirectPow5(1 - vohc);
  const float f90 = min(dot(s.f0, float3(16.6666679, 16.6666679, 16.6666679)), 1.0);
  const float3 f = saturate(((f90 - s.f0) * fc + s.f0) + (tf * s.f0) * tf_strength);
  float e, b;
  GameDfgFit(r, nol, e, b);
  const float3 msc = MultiScatterCompensation(s.f0, e);
  const float kd = saturate(1 - dot(msc * ((e - b) * s.f0 + b), float3(0.333333343, 0.333333343, 0.333333343)));
  const float spec_s = (a2 * kDirectInvPi * nol) / (d * d) * energy * vis;
  const float s_ms = GameSpecMs(nol, novc, s.sqrt_one_minus_ao, GameKr(r));
  const float d_ms = GameDiffMs(nol, s.sqrt_one_minus_ao);
  specular = (spec_s * falloff) * f * msc * min(shadow, s_ms);
  diffuse = s.diffuse_color * ((1 - s.gd.b) * falloff * nol * kDirectInvPi * kd * min(shadow, d_ms)) +
            s.diffuse_color * (s.gd.b * 0.0795774683 * falloff * kd * min(shadow, s.aoc));
}

void GameSkinTerms(GameSurface s, float3 l, float falloff, float inv_dist, float sr, float shadow,
                   out float3 diffuse, out float3 specular) {
  const float r1 = max(0.0399999991, s.gb.b * 0.577000022), r2 = max(0.0399999991, s.gb.b);
  const float r = (r2 - r1) * 0.850000024 + r1;
  const float nol_raw = dot(s.n, l), nol = GameWrapNoL(nol_raw, sr, falloff);
  const float a = r * r, sin_alpha = saturate(((1 - a) * sr) * inv_dist);
  float noh, vohc, novc;
  GameSphereMaxNoH(nol_raw, dot(s.n, s.v), dot(s.v, l), sin_alpha, noh, vohc, novc);
  const float a1 = r1 * r1, a_2 = r2 * r2, a2_1 = a1 * a1, a2_2 = a_2 * a_2;
  const float q1 = (noh * noh) * (a2_1 - 1) + 1, q2 = (noh * noh) * (a2_2 - 1) + 1;
  const float d1 = (a2_1 * kDirectInvPi) * GameEnergy(a1, a2_1, sin_alpha, vohc) / (q1 * q1);
  const float d2 = (a2_2 * kDirectInvPi) / (q2 * q2) * GameEnergy(a_2, a2_2, sin_alpha, vohc);
  const float f0 = 0.0465205647 - s.wet * 0.0401335284;
  const float d = (d2 - d1) * 0.850000024 + d1;
  const float vis = 0.5 / (a * ((novc + nol) - (nol * 2) * novc) + (nol * 2) * novc);
  const float facing = novc * (s.gd.r - 1) + 1;
  const float f = DirectPow5(1 - vohc) * (min(2.32602835 - s.wet * 2.00667644, 1.0) - f0) + f0;
  const float kd = saturate(1 - f0);
  const float s_ms = GameSpecMs(nol, novc, s.sqrt_one_minus_ao, GameKr(r));
  const float d_ms = GameDiffMs(nol, s.sqrt_one_minus_ao);
  specular = (facing * nol * vis * d * f * falloff * min(shadow, s_ms)).xxx;
  diffuse = s.diffuse_color * (falloff * nol * kDirectInvPi * kd * min(shadow, d_ms));
}

void GameEyeTerms(GameSurface s, float3 l, float falloff, float inv_dist, float sr, float shadow,
                  out float3 diffuse, out float3 specular) {
  const float r = max(0.0399999991, s.gb.b);
  const float nol_raw = dot(s.n, l), nol = GameWrapNoL(nol_raw, sr, falloff);
  const float a = r * r, a2 = a * a, sin_alpha = saturate(((1 - a) * sr) * inv_dist);
  const float iris_nol = GameWrapNoL(dot(s.ne, l), sr, falloff);
  float noh, vohc, novc;
  GameSphereMaxNoH(nol_raw, dot(s.n, s.v), dot(s.v, l), sin_alpha, noh, vohc, novc);
  const float energy = GameEnergy(a, a2, sin_alpha, vohc);
  const float f0 = 0.0387251824 - s.wet * 0.0348016247;
  const float sclera = s.gb.r, depth = saturate(s.gc.a);
  const float3 dn = normalize(s.gd.rgb * 2 - 1), ne = s.ne;
  const float3 lr = normalize((l - ne) * 0.671140909 + ne);
  const float3 bt = normalize(cross(ne, dn));
  const float x = dot(lr, dn), y = dot(bt, lr);
  const float p = max(0.00999999978, 1 - saturate((depth * 2.70000005) * sqrt(y * y + x * x)));
  const float qx = y * 0.779999971, qy = x * 0.779999971 + depth * 2.0;
  const float q = saturate(p - sqrt(qx * qx + qy * qy) * 0.550000012);
  const float caustic = max(1.0, 1 / p) * min((1 / p) * q, 1.0);
  const float iris_soft = saturate(1 - (1 - iris_nol) * (1 - iris_nol));
  float e, b;
  GameDfgFit(0.08, novc, e, b);  // the eye's fit is the default lit one's at roughness 0.08
  const float msc = MultiScatterCompensation(0.0387251824, e).x;
  const float kd_e = saturate(1 - msc * ((e - b) * 0.0387251824 + b));
  const uint pk = uint(s.gd.a * 255.0 + 0.5);
  const float cx = (float(max(1u, pk & 15u)) - 8.0) * 0.142857149, cy = (float(max(1u, (pk >> 4) & 15u)) - 8.0) * 0.142857149;
  const float3 c = normalize(float3(cx, cy, sqrt(max(0.0, 1 - (cx * cx + cy * cy)))));
  const float3 nc = c.x * dn + c.y * bt + c.z * ne;
  const float iris_wrap = pow(max(0.0, (dot(nc, lr) + 1) * 0.5), 3.0);
  const float eye_aos = max(0.00100000005, sqrt(max(0.0, 1 - s.gb.g)));
  const float iris_ms_x = saturate((1 / eye_aos) * iris_wrap), iris_ms = iris_ms_x * iris_ms_x;
  const float diff_nol = (iris_nol - iris_wrap) * sclera + iris_wrap;
  const float iris_term = caustic * caustic * 1.20000005 * iris_soft * kd_e;
  const float diff_scale = (1 - iris_term) * sclera + iris_term;
  const float diff_occ = (s.contact - iris_ms) * sclera + iris_ms;
  const float d = (noh * noh) * (a2 - 1) + 1;
  const float vis = 0.5 / (a * ((novc + nol) - (nol * 2) * novc) + (nol * 2) * novc);
  const float f = DirectPow5(1 - vohc) * (min(1.93625915 - s.wet * 1.74008119, 1.0) - f0) + f0;
  const float kd_s = saturate(1 - f0);
  const float spec_s = a2 * kDirectInvPi * nol * energy / (d * d) * vis * f;
  const float s_ms = GameSpecMs(nol, novc, s.eye_sqrt_one_minus_ao, GameKr(r));
  const float d_ms = GameDiffMs(diff_nol, s.eye_sqrt_one_minus_ao);
  specular = (spec_s * falloff * min(shadow, min(s_ms, s.contact))).xxx;
  diffuse = s.diffuse_color * (falloff * diff_scale * diff_nol * kDirectInvPi * kd_s * min(shadow, min(d_ms, diff_occ)));
}

// The game's highlight on hair is a lacquered card's: on smooth dark hair 18 to 30% of what a white card there gives back.
// A strand of any colour mirrors 5% and spreads it all round itself: over a head at most 10% (Chiang et al. 2016, "A
// Practical and Controllable Hair and Fur Model", beside it in docs/recon.md, "Black hair in the sun"). So its highlight
// levels off toward this much here, with the same light in all over the head.
static const float kHairGleamMost = 0.12 * kDirectInvPi;
static bool g_as_game = false;  // the game's own terms, for the tests against its picture
float HairGleam(float spec) { return g_as_game ? spec : spec / (1 + spec / kHairGleamMost); }

void GameHairTerms(GameSurface s, float3 l, float falloff, float inv_dist, float sr, float shadow,
                   out float3 diffuse, out float3 specular) {
  const float r = max(0.0399999991, s.gb.b);
  const float3 n = s.n, v = s.v;
  const float nova = dot(n, v);
  const float3 x = normalize(n * nova - v);
  const float xol = dot(x, l);
  const float3 y = normalize(l - x * xol);
  const float3 t = normalize(s.gd.rgb * 2 - 1);
  const float tol = dot(t, l), vol = dot(v, l), xov = dot(x, v);
  const float noy = dot(n, y), yol = dot(y, l), yov = dot(y, v);
  const float3 z = normalize(cross(y, x));
  const float zov = dot(z, v), zol = dot(z, l);
  const float nol = GameWrapNoL(yol, sr, falloff);
  const float sin_a = saturate((sr * 0.769600034) * inv_dist);
  float yolc = yol, volc = vol;
  bool snap = false;
  if (sin_a > 0) {
    const float cos_a = sqrt(max(0.0, 1 - sin_a * sin_a));
    const float rol = (yol * 2) * yov - vol;
    if (!(rol >= cos_a)) {
      const float r_inv = rsqrt(max(9.99999975e-06, 1 - rol * rol)) * sin_a;
      yolc = r_inv * (yov - rol * yol) + cos_a * yol;
      volc = r_inv * (((yov * yov) * 2 - 1) - rol * vol) + cos_a * vol;
    } else {
      snap = true;
    }
  }
  const float inv_len_h = rsqrt(max(9.99999975e-06, volc * 2 + 2));
  const float noh2 = inv_len_h * (yolc + yov), xoh2 = inv_len_h * (xov + xol), zoh2 = inv_len_h * (zol + zov);
  const float noh1 = snap ? 1.0 : noh2, xoh1 = snap ? 0.0 : xoh2, zoh1 = snap ? 0.0 : zoh2;
  const float voh1 = snap ? abs(yov) : min(inv_len_h * (volc + 1), 1.0);
  const float vohc = max(9.99999975e-06, voh1);
  const float novh = saturate(max(9.99999975e-06, abs(yov)));
  const float tl = saturate(-tol);
  const float self_shadow = pow(max(0.0, 1 - tl * tl), 24.0);
  const float f0 = 0.0465205647 - s.wet * 0.0401335284;
  const float f = DirectPow5(1 - vohc) * (min(2.32602835 - s.wet * 2.00667644, 1.0) - f0) + f0;
  const float a = r * r, ax = a * 0.550000012, ay = a * 1.45000005, a2 = a * a;
  const float vis = 0.5 / (sqrt((xol * ax) * (xol * ax) + (zol * ay) * (zol * ay) + nol * nol) * novh +
                           sqrt((zov * ay) * (zov * ay) + (xov * ax) * (xov * ax) + novh * novh) * nol);
  const float s1 = (xoh1 * xoh1) * 2.63636374 + (noh1 * noh1) * (a2 * 0.797500014) + (zoh1 * zoh1) * 0.37931034;
  const float sx = (xoh2 * xoh2) * 2.63636374 + (zoh2 * zoh2) * 0.37931034;
  const float s2x = sx + (noh2 * noh2) * 0.199374974, s3x = sx + (noh2 * noh2) * 0.797500014;
  const float d2 = 0.0634630248 / (s2x * s2x), d3 = 0.253852129 / (s3x * s3x);
  const float energy = GameEnergy(a, a2, sin_a, vohc);
  const float kd = saturate(1 - f0);
  const float tt = exp2((tol * tol) * -12.0);
  const float wn = saturate((noy + 1) * 0.392699093);
  const float s2 = (1 - xol * xol) * (1 - xol * xol);
  const float phase = s2 * ((((volc * volc) + 1) * 0.00807102676) * pow(max(0.0, volc * 1.79999995 + 1.80999994), -1.5) -
                            0.0795774683) + 0.0795774683;
  const float k = rsqrt(max(0.0625, 1 - xol * xol));
  const float3 dc = s.diffuse_color;
  const float3 c1 = pow(dc, k), c2 = pow(dc, k * 0.5);
  const float n1 = dot(dc, kDirectLum) / max(9.99999975e-05, dot(c1, kDirectLum));
  const float n2 = dot(dc, kDirectLum) / max(9.99999975e-05, dot(c2, kDirectLum));
  const float spec_r = HairGleam(a2 * 0.253852129 * nol * self_shadow * vis / (s1 * s1) * f * energy * wn);
  const float wd3 = wn * d3;
  const float lobe_t = self_shadow * nol * kd * (((wn * d2) - (wd3 - (tt * 0.5) * wd3)) * 0.150000006 +
                                                 (wd3 - (tt * 0.5) * wd3));
  const float lobe_s = self_shadow * 0.425000012 * kd * tt * phase;
  const float half_lambert = nol * 0.5 + 0.5;
  const float sq = s.sqrt_one_minus_ao;
  const float s_ms_x = saturate((1 / max(0.001, pow(1 - saturate(nova), 4) * sq * GameKr(r))) * half_lambert);
  const float d_ms_x = saturate((1 / max(0.001, sq)) * half_lambert);
  const float s_ms = s_ms_x * s_ms_x, d_ms = d_ms_x * d_ms_x;
  specular = (spec_r * falloff * min(shadow, s_ms)).xxx;
  diffuse = c1 * (lobe_t * falloff * n1 * min(shadow, d_ms)) + c2 * (lobe_s * falloff * n2 * min(shadow, d_ms * d_ms));
}

void GameClothTerms(GameSurface s, float3 l, float falloff, float inv_dist, float sr, float shadow,
                    out float3 diffuse, out float3 specular) {
  const float r = max(0.5, s.gb.b), a = r * r, a2 = a * a;
  const float nol_raw = dot(s.n, l), nol = GameWrapNoL(nol_raw, sr, falloff);
  const float sin_alpha = saturate(((1 - a) * sr) * inv_dist);
  float noh, vohc, novc;
  GameSphereMaxNoH(nol_raw, dot(s.n, s.v), dot(s.v, l), sin_alpha, noh, vohc, novc);
  const float energy = GameEnergy(a, a2, sin_alpha, vohc);
  const float q = (noh * noh) * (a2 - 1) + 1;
  const float dg = (a2 * kDirectInvPi) / (q * q);
  const float inv_a2 = 1 / a2;
  const float ds = ((inv_a2 + 1) * kDirectInvPi) * pow(max(0.0078125, 1 - noh * noh), inv_a2);
  const float d = ((novc * 0.5) * (dg - ds) + ds) * energy;
  const float vis = 0.25 / ((novc + nol) - novc * nol);
  const float f0 = 0.0672153756 - s.wet * 0.0528934859;
  const float f = DirectPow5(1 - vohc) * (min(3.3607688 - s.wet * 2.6446743, 1.0) - f0) + f0;
  const float kd = saturate(1 - f0);
  const float3 spec_c = f * d * vis + s.diffuse_color * ((1 - s.gd.r) * kd * d);
  const float s_ms = GameSpecMs(nol, novc, s.sqrt_one_minus_ao, GameKr(s.gb.b));
  const float d_ms = GameDiffMs(nol, s.sqrt_one_minus_ao);
  specular = spec_c * (nol * falloff * min(shadow, s_ms));
  diffuse = s.diffuse_color * (s.gd.r * falloff * nol * kd * kDirectInvPi * min(shadow, d_ms));
}

// The shading model's terms: diffuse (with the part lit from every direction) and specular, per unit of light.
void GameShade(GameSurface s, float3 l, float falloff, float inv_dist, float sr, float shadow, out float3 diffuse,
               out float3 specular) {
  diffuse = 0;
  specular = 0;
  if (s.model == kGameDefaultLit || s.model == kGameSubsurfaceProfile)
    GameDefaultLitTerms(s, l, falloff, inv_dist, sr, shadow, diffuse, specular);
  else if (s.model == kGamePreintegratedSkin) GameSkinTerms(s, l, falloff, inv_dist, sr, shadow, diffuse, specular);
  else if (s.model == kGameEye) GameEyeTerms(s, l, falloff, inv_dist, sr, shadow, diffuse, specular);
  else if (s.model == kGameHair) GameHairTerms(s, l, falloff, inv_dist, sr, shadow, diffuse, specular);
  else if (s.model == kGameCloth) GameClothTerms(s, l, falloff, inv_dist, sr, shadow, diffuse, specular);
}

// A lamp's radiance at `surface` (translated world; `pre` the View's PreViewTranslation), its light texture aside:
// `l` gives the direction toward it (GameLightTextureUv), 0 where it lights nothing. `shadow` 1 unshadowed (the game's
// lamps drawn before the sun, which bind a white 1x1 attenuation), else the game's attenuation .x * .z where the
// light's LightContextBitField has 0x20000, or our visibility; it is min()'d with the AO's micro-shadows.
void GameLampRadiance(GameSurface s, float3 surface, float3 pre, float4 rows[7], float shadow, out float3 diffuse,
                      out float3 specular, out float3 l) {
  diffuse = 0;
  specular = 0;
  l = 0;
  if (!(shadow > 0 && rows[1].w > 0)) return;  // zero inverse reach for a lamp with only soft light
  const float3 to = TranslateLight(rows[1].xyz, pre) - surface;
  const float dist_sqr = dot(to, to);
  const float sr = rows[6].x, inv_r = rows[1].w;
  const float q = (inv_r * inv_r) * dist_sqr;
  float mask = saturate(1 - q * q);
  mask *= mask * (dist_sqr >= sr * sr ? 1.0 : 0.0);
  if (dist_sqr > 9.99999975e-05) l = to * rsqrt(dist_sqr);
  if (rows[5].x > -2) {
    const float spot = saturate((dot(l, rows[3].xyz) - rows[5].x) * rows[5].y);
    mask *= spot * spot;
  }
  if (!(mask > 0)) return;
  const float dist_c = max(9.99999975e-05, max(1.0, dist_sqr));
  GameShade(s, l, 1 / dist_c, rsqrt(dist_c), sr, shadow, diffuse, specular);
  diffuse *= mask * rows[2].xyz;
  specular *= mask * rows[2].xyz;
}

#include "lamps/lamp_pattern.hlsli"

float2 GameLightTextureUv(float4 rows[7], float3 l) {
  return LampImageUv(rows[3].xyz, rows[4].xyz, l);
}

// The sun's radiance, shadowed by `shadow` (its attenuation as the game fades it, or our visibility).
void GameSunRadiance(GameSurface s, float4 rows[7], float shadow, out float3 diffuse, out float3 specular) {
  diffuse = 0;
  specular = 0;
  if (!(shadow > 0)) return;
  const float3 l = rows[3].xyz;
  const float dist_c = max(9.99999975e-05, max(1.0, dot(l, l)));
  GameShade(s, l, 1 / dist_c, rsqrt(dist_c), rows[6].x, shadow, diffuse, specular);
  diffuse *= rows[2].xyz;  // the sun's outputs take no falloff (only its horizon wrap and sphere do)
  specular *= rows[2].xyz;
}

#endif
