// Hair, fur, brows and lashes in layers: what the game's dithering stands for, worked out at each pixel.
// SPDX-License-Identifier: MIT
//
// The game draws such a material dithered: a fragment stays where its opacity is over a noise value that all layers at
// the pixel share. Averaged over the noise the picture is: from the front, each layer covers what its opacity is over
// that of the layers before it. One frame has one noise value a pixel, so one of those surfaces, lit; upscalers keep
// that as grain. The game still draws and lights the hair this way. Beside it each hair draw goes into kLayers layers:
//   layer k           the nearest fragment more opaque than the layer's threshold: base colour with its opacity, normal
//                     with the draw's ID, and depth
//   the visible hair  the same of the fragment the game's own draw left visible (alpha 0: no hair there)
// The layers are the samples of multisampled targets, all of them at the pixel's centre: one draw fills them all, its
// pixel shader's coverage saying which layers a fragment is opaque enough for.
// After lighting and fog, Light takes the light of every visible hair pixel (its colour / its base colour) and Resolve
// puts each pixel together: every layer's own base colour and opacity, lit as the pixels round it are that show the
// same draw at that depth and lie, and behind them what shows between the hair.
//
// Opacities count as shares of g_solid. Hair is painted 80 to 85% opaque where it is dense, and yet the game's picture
// shows it solid there: in six captures the shown density is the opacity over 0.78 (docs/layered-hair.md).

#define kLayers 4

cbuffer Params : register(b0) {
  uint2 g_size;            // size of the level being written
  uint2 g_source_size;     // size of the level being read (Downsample)
  uint g_debug;            // 0 = off, 1 = the hair's opacity, 2 = its light alone, 3 = the game's own hair pixels
  uint g_snapshot_mask;    // bit 0 = R11G11B10_FLOAT, bit 1 = RGBA16F
  float g_spread;          // how far light is taken from, in pixels (the Gaussian's deviation)
  float g_depth_tolerance; // relative depth difference at which another pixel's light counts 1/e
  float g_normal_power;    // how much alike two strands must lie
  float g_solid;           // a strand this opaque counts as solid
  uint2 g_pad;
};

static const uint kLevels = 6;
static const float kMaxLight = 64.0;
static const int kReach = 2;

Texture2DMS<float4> g_albedo : register(t0);     // base colour, opacity
Texture2DMS<float4> g_normal : register(t1);     // normal as the G-buffer has it, draw ID
Texture2DMS<float> g_layer_depth : register(t2);
Texture2D<float> g_depth : register(t3);         // the scene's, with the game's own hair in it
Texture2D<float4> g_scene : register(t4);
Texture2D<float4> g_light[kLevels] : register(t5);  // hair: its light; the rest (level 0): its colour. a = depth
Texture2D<float> g_id[kLevels] : register(t11);     // the draw's ID, 0 where no hair is visible
Texture2D<float4> g_visible_albedo : register(t17);
Texture2D<float4> g_visible_normal : register(t18);
RWTexture2D<float4> g_out : register(u0);
RWTexture2D<float> g_out_id : register(u1);
RWTexture2D<float4> g_before_packed : register(u2);
RWTexture2D<float4> g_before_wide : register(u3);

float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// Dark channels of a coloured base colour would make huge ratios: each is at least a third of its luminance.
float3 Divisor(float3 albedo) { return max(albedo, max(Luminance(albedo) * (1.0 / 3.0), 0.01)); }

[numthreads(8, 8, 1)]
void Light(uint2 p : SV_DispatchThreadID) {
  if (any(p >= g_size)) return;
  const float4 surface = g_visible_albedo[p];
  const float3 scene = g_scene[p].rgb;
  const bool hair = surface.a > 0.0;
  g_out[p] = float4(hair ? min(scene / Divisor(surface.rgb), kMaxLight) : scene, g_depth[p]);
  g_out_id[p] = hair ? g_visible_normal[p].a : 0.0;
}

// Device depth (reversed Z) is proportional to 1 / view depth, so a ratio of two is the ratio of the view depths.
float Apart(float a, float b) { return abs(a - b) / max(max(a, b), 1e-9); }

// The next level, for hair none of whose light is near: of four texels the nearest hair's, averaged with its draw's.
[numthreads(8, 8, 1)]
void Downsample(uint2 p : SV_DispatchThreadID) {
  if (any(p >= g_size)) return;
  float4 s[4];
  float id[4];
  float nearest = 0.0, nearest_id = 0.0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const uint2 q = min(p * 2 + uint2(i & 1, i >> 1), g_source_size - 1);
    s[i] = g_light[0][q];
    id[i] = g_id[0][q];
    if (id[i] > 0.0 && s[i].a > nearest) {
      nearest = s[i].a;
      nearest_id = id[i];
    }
  }
  float3 sum = 0.0;
  float count = 0.0;
  [unroll] for (uint k = 0; k < 4; ++k) {
    if (nearest_id == 0.0 || id[k] != nearest_id || Apart(s[k].a, nearest) > 0.03) continue;
    sum += s[k].rgb;
    count += 1.0;
  }
  g_out[p] = count > 0.0 ? float4(sum / count, nearest) : 0.0;
  g_out_id[p] = count > 0.0 ? nearest_id : 0.0;
}

// The light of a draw at a depth from the coarser levels, the finest that has any. w = 0: none.
float4 FarLight(uint2 p, float id, float depth) {
  float4 sum = 0.0;
  for (uint level = 1; level < kLevels && sum.w <= 0.0; ++level) {
    const int2 size = int2(max(g_size >> level, uint2(1, 1)));
    const float2 center = (float2(p) + 0.5) / float(1u << level) - 0.5;
    const int2 base = int2(floor(center + 0.5));
    for (int i = 0; i < 9; ++i) {
      const int2 q = clamp(base + int2(i % 3 - 1, i / 3 - 1), int2(0, 0), size - 1);
      const float4 light = g_light[NonUniformResourceIndex(level)][q];
      if (g_id[NonUniformResourceIndex(level)][q] != id || Apart(light.a, depth) > 0.06) continue;
      const float2 d = float2(q) - center;
      sum += float4(light.rgb, 1.0) / (1.0 + dot(d, d));
    }
  }
  return sum;
}

[numthreads(8, 8, 1)]
void Resolve(uint2 p : SV_DispatchThreadID) {
  if (any(p >= g_size)) return;
  const float4 scene = g_out[p];
  if (g_snapshot_mask & 1) g_before_packed[p] = scene;
  if (g_snapshot_mask & 2) g_before_wide[p] = scene;
  const float own_id = g_id[0][p];
  if (g_debug == 3) {
    g_out[p] = float4((own_id > 0.0 ? 1.0 : 0.0).xxx, scene.a);
    return;
  }
  if (g_albedo.Load(p, 0).a <= 0.0) {  // no hair at all
    if (g_debug != 0) g_out[p] = float4(0.0.xxx, scene.a);
    return;
  }

  float4 albedo[kLayers];
  float3 normal[kLayers];
  float id[kLayers], depth[kLayers];
  bool own_surface[kLayers];  // not the same as the layer before: solid hair is one surface in all of them
  uint k;
  [unroll] for (k = 0; k < kLayers; ++k) {
    albedo[k] = g_albedo.Load(p, k);
    albedo[k].a = min(albedo[k].a / g_solid, 1.0);
    const float4 n = g_normal.Load(p, k);
    normal[k] = normalize(n.xyz * 2.0 - 1.0 + 1e-5);
    id[k] = albedo[k].a > 0.0 ? n.a : 0.0;
    depth[k] = g_layer_depth.Load(p, k);
    own_surface[k] = id[k] > 0.0 && (k == 0 || depth[k] != depth[k - 1] || albedo[k].a != albedo[k - 1].a);
  }

  // The pixels round this one: their light to the layers they show, and whether something solid hides a layer here (the
  // back of the head behind a face): how many show what is no hair before it, and how many show as deep as it.
  const float own_depth = g_depth[p];
  const float falloff = -0.5 / (g_spread * g_spread);
  // (Light is summed as colour over base colour, so that dark strands with a shine do not count for more than they show.)
  float3 lit[kLayers], base[kLayers];
  [unroll] for (k = 0; k < kLayers; ++k) lit[k] = base[k] = 0.0;
  float hidden[kLayers], open[kLayers];
  [unroll] for (k = 0; k < kLayers; ++k) hidden[k] = open[k] = 0.0;
  int x, y;
  [loop] for (y = -kReach; y <= kReach; ++y) {
    [loop] for (x = -kReach; x <= kReach; ++x) {
      const int2 q = int2(p) + int2(x, y);
      if (any(q < 0) || any(q >= int2(g_size))) continue;
      const float3 there = g_light[0][q].rgb;
      const float there_depth = g_depth[q], there_id = g_id[0][q];
      const float near = exp(falloff * dot(float2(x, y), float2(x, y)));
      const float close = exp(-0.7 * dot(float2(x, y), float2(x, y)));
      [unroll] for (k = 0; k < kLayers; ++k) {
        if (!own_surface[k]) continue;
        if (there_depth <= depth[k] * 1.0001) open[k] += close;
        else if (there_id <= 0.0 && there_depth < own_depth) hidden[k] += close;
      }
      if (there_id <= 0.0) continue;
      const float3 lie = normalize(g_visible_normal[q].xyz * 2.0 - 1.0 + 1e-5);
      const float3 painted = Divisor(g_visible_albedo[q].rgb);
      [unroll] for (k = 0; k < kLayers; ++k) {
        if (!own_surface[k] || id[k] != there_id) continue;
        const float apart = Apart(there_depth, depth[k]);
        const float w = near * exp(-apart / g_depth_tolerance) * pow(saturate(dot(lie, normal[k])), g_normal_power);
        lit[k] += there * painted * w;
        base[k] += painted * w;
      }
    }
  }

  float3 color = 0.0, light_sum = 0.0;
  float covered = 0.0, weight = 0.0, last = own_depth + 1.0;
  [unroll] for (k = 0; k < kLayers; ++k) {
    if (!own_surface[k]) continue;
    const float shown = own_id <= 0.0 ? (depth[k] < own_depth ? 0.0 : 1.0)
                                      : (hidden[k] > 0.0 ? open[k] / (open[k] + hidden[k]) : 1.0);
    const float share = albedo[k].a * shown - covered;
    if (share <= 0.0) continue;
    covered += share;
    last = min(last, depth[k]);
    float3 l;
    if (Luminance(base[k]) > 1e-3) {
      l = lit[k] / base[k];
    } else {
      const float4 far_light = FarLight(p, id[k], depth[k]);
      if (far_light.w <= 0.0) continue;  // (no light of its draw anywhere near: the others take its share)
      l = far_light.rgb / far_light.w;
    }
    color += share * Divisor(albedo[k].rgb) * l;
    light_sum += share * l;
    weight += share;
  }
  if (g_debug == 1) {
    g_out[p] = float4(covered.xxx, scene.a);
    return;
  }
  if (weight <= 0.0) {
    if (g_debug != 0) g_out[p] = float4(0.0.xxx, scene.a);
    return;
  }
  if (g_debug == 2) {
    g_out[p] = float4(light_sum / weight * 0.2, scene.a);
    return;
  }
  // What lies behind the hair shows at the pixel itself or at those round it.
  const float left = 1.0 - covered;
  if (left > 0.002) {
    float4 back = 0.0;
    const float farther = last * (1.0 - 1e-5);
    if (own_id <= 0.0) {
      back = float4(scene.rgb, 1.0);
    } else {
      [loop] for (y = -kReach; y <= kReach; ++y) {
        [loop] for (x = -kReach; x <= kReach; ++x) {
          const int2 q = int2(p) + int2(x, y);
          if (any(q < 0) || any(q >= int2(g_size))) continue;
          // (Hair round it is none of what lies behind: any at this pixel is in its layers.)
          if (g_depth[q] >= farther || g_id[0][q] > 0.0) continue;
          back += float4(g_light[0][q].rgb, 1.0) * exp(-0.7 * dot(float2(x, y), float2(x, y)));
        }
      }
    }
    if (back.w > 0.0) {
      color += left * back.rgb / back.w;
      weight += left;
    }
  }
  g_out[p] = float4(color / weight, scene.a);
}
