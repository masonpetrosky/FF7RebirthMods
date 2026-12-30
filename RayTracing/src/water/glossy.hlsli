// Shared by both lighting modes. Include after probes_common, game_surface and ggx.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_GLOSSY_HLSLI
#define FF7RT_GLOSSY_HLSLI

// Whether a surface of shading model `model` gets a reflection of rays of its own: any but hair, which is thinner than a
// pixel, and what is not lit at all.
bool TakesReflection(uint model) { return model != kGameHair && model != 0u; }

// Of those, the ones that path_indirect.hlsl traces such rays for: metals, and what is smoother than the tier's cut. The
// others reflect what the rays of their diffuse light find, as skin does and what lets light through (model 2).
float GlossyCut(uint tier) { return tier == 0u ? 0.20 : tier == 1u ? 0.35 : 0.45; }
bool OwnReflection(uint model, float metallic, float roughness, uint tier) {
  return !GameSkin(model) && model != 2u && (metallic >= 0.10 || roughness < GlossyCut(tier));
}

// A frame's specular sample for Ray Reconstruction is the ray's light times the ray's weight over the weights' mean:
// the frames' mean is then the lobe's weighted mean, which the composite's factor (that mean of the weights, by the
// game's own fit, times the multiple-scattering term) turns into the specular light. Until stage 7 item 5 the sample
// was the ray's light alone (a GGX ray's weight divided by itself; a rough surface's cosine ray unweighted): the plain
// mean of the light where the weighted mean belongs, 27% too bright at Kalm's median tile for the surfaces with GGX
// rays of their own and 31-52% for the rough ones (docs/plan.md). The mean of a GGX sample's weights for `f0`:
float GgxMeanWeight(float f0, float roughness, float nov) {
  float e, bias;
  GameDfgFit(roughness, nov, e, bias);
  return max(f0 * (e - bias) + bias, 1e-4);
}
// The most of the sky's share a frame's sample hands to the composite (the share is such a weight, not a fraction).
static const float kSkyShareMax = 16.0;

#if PATH_INDIRECT_SPEC || SHARED_GLOSSY
// What the day is raised by for a reflection's surface: nothing where it is a mirror, for that shows a wall as the eye sees
// it there (SeenLight).
float RaiseOfReflection(SurfaceRays s, float roughness, uint seed) {
  return BroadLobe(roughness) > 0 ? EyeRaise(s.surface, s.normal, DynamicSurfaceKind(s.surface) != 0u, seed) : 1;
}

// Use the same first-hit material, moving occluders and BRDF normalization
// for independent RT reflections and joint PT.
float4 GlossySample(SurfaceRays s, float raise, uint2 pixel, uint frame, float3 v, float nov, float f0, float roughness,
                    float alpha, uint trace_mask, uint s_rays, float emissive_cap, bool sky_to_composite,
                    bool static_only, bool normalize_here, out float hit) {
  float3 t, b;
  Basis(s.normal, t, b);
  const float3 v_local = float3(dot(v, t), dot(v, b), nov);
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x7A21u)));

  const float3 sky = BounceSky();
  g_mirror = 1 - BroadLobe(roughness);  // (day_light.hlsli, shown_light.hlsli)
  DayShow(raise);
  bool start_checked;  // SeenThroughOrigin asked for this pixel (once: here, or by the first ray that ends over it)
  float3 ray_origin = OpenRayOrigin(s, start_checked);
  float3 sum_rgb = 0;
  float sum_w = 0;
  float sky_w = 0;
  float hit_sum = 0;
  float hit_w = 0;
  [loop] for (uint sr_i = 0u; sr_i < s_rays; ++sr_i) {
    const float3 h_local = SampleGgxVndf(v_local, alpha, float2(Random(state), Random(state)));
    const float3 h = normalize(h_local.x * t + h_local.y * b + h_local.z * s.normal);
    const float voh = dot(v, h);
    const float3 l = 2.0 * voh * h - v;
    const float nol = dot(s.normal, l);
    if (nol > 0.0) {
      const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
      if (w > 0.0) {
        sum_w += w;
        if (dot(l, s.geometric) > 0.0) {
          float first_t = -1.0;
          float3 s_rad = 0;
          [loop] for (uint attempt = 0u; attempt < 2u; ++attempt) {
            s_rad = GatherRayDirectSpec(ray_origin, l, sky, state, first_t, trace_mask, !sky_to_composite, emissive_cap,
                                        static_only);
            float3 open_origin;
            if (start_checked || !SeenThroughSuspect(s, ray_origin, l, first_t)) break;
            start_checked = true;
            if (!SeenThroughOrigin(s, open_origin)) break;
            ray_origin = open_origin;
          }
          // (The sky's own share is the game's picture of the place, which has its mist in it.)
          if (first_t >= 0.0 || !sky_to_composite)
            s_rad = ThroughMist(ray_origin, l, first_t >= 0.0 ? first_t : kMistEnds, s_rad, state);
          sum_rgb += w * s_rad;
          if (first_t >= 0.0) {
            hit_sum += w * first_t;
            hit_w += w;
          } else if (sky_to_composite) {
            sky_w += w;
          }
        } else {
          hit_w += w;
        }
      }
    }
  }
  // The rays' light by their weights, over the weights' mean (GgxMeanWeight's note); a frame whose rays all went
  // below the surface is a sample of no light, not a frame without one (the game's own reflection stayed there).
  const float mean_w = normalize_here ? max(sum_w, 1e-6) : GgxMeanWeight(f0, roughness, nov) * float(s_rays);
  const float3 rad = sum_rgb / mean_w;
  const float sky_f = sky_to_composite ? min(sky_w / mean_w, kSkyShareMax) : 0.0;
  hit = hit_w > 0.0 ? (hit_sum / hit_w) : 65504.0;
  return float4(rad, sky_f > 0.0 ? -(2.0 + sky_f) : 1.0);
}
#endif
#endif
