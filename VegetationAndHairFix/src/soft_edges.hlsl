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
// Which hair pixels are visible, and so whose light is known, changes with the noise from frame to frame. Light taken
// from one frame alone flickers in blots as large as it is spread. So it is a running mean: each pixel keeps the light
// of two surfaces (the first and the last that show), how much light went into it and their depths. The next frame
// takes it along the hair's motion, for surfaces at the same depth, and adds its own by how much it knows.
// The camera's jitter counts as motion too (the game's motion leaves it out). Without it the light keeps to the pixels
// instead of the hair, and the upscaler, which goes by the jitter, shows each of them as a square.
// What lies behind the hair is kept the same way, with how often it is seen: through deep hair one pixel in hundreds
// shows it for one frame, and a bright room behind dark hair flashed up around each of them.
// Ray-traced light comes here as noise that Ray Reconstruction cleans afterwards: a wall is dark but for single pixels a
// hundred times as bright. Averaged, each of those was a round spot at the hair's edge for some ten frames, no noise any
// more but a light, and stayed in the picture as a spark (docs/layered-hair.md, "Sparks before ray-traced light"). So
// with g_noise only the usual light behind the hair is averaged. What is over it goes on as it came, to single pixels,
// as often as the hair lets it through.
//
// What the game draws see-through (glass, smoke) comes after the fog and so after Resolve, tested against the depth of
// the hair it shows at a pixel: a window tints its room between the strands only where the game left the room visible.
// So where it did, Resolve leaves the room alone (g_later) and keeps the hair's part in g_mixed, and Finish, once all
// that is drawn, puts the two together. Where the game shows hair, Finish takes what has become of the pixels round it
// that show the room for what lies behind the hair there.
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
  float g_history;         // the most a kept light counts, in weights of one frame's (0: none is kept)
  uint g_later;            // 1: Finish follows
  float2 g_jitter_back;    // the camera's jitter of the frame before less this one's, in pixels
  uint g_noise;            // the scene is ray tracing's noise, still to be cleaned: a number of this frame's own. 0: not
};

static const uint kLevels = 6;
static const float kMaxLight = 64.0;
static const int kReach = 2;
static const uint kKept = 2;
static const float kBackShare = 0.125;  // what one frame counts in what is kept of the back
static const float kBackMost = 2.0;     // it shows at most this many times as much as it is seen round the pixel
// With g_noise: what lies behind counts as usual up to this many times the square of its mean root (which one pixel of
// many hardly moves), with what is kept as half of the pixels round it.
static const float kUsual = 2.0;
static const float kUsualKept = 0.5;
// The relative depth difference at which a kept light counts 1/e: strands lie millimetres apart, and a wide one mixes
// their light (a tenth of the fine detail at 0.004); but a strand that moves on the screen moves in depth too, about
// 0.0006 for a pixel (its size against the distance), and a tight one then drops the light.
static const float kKeptDepth = 0.001;
static const float kKeptDepthMoved = 0.002;  // more of it for each pixel moved
static const float kKeptDepthMost = 0.006;
// The light a strand is shown with is the mean of its own and those kept round it, at most about this far apart in depth.
// What is kept stays as sharp as it was: mixed there, it would spread farther with every frame. (Sunlight reaches single
// strands between others, so a pixel's own light alone is a crumb: a moving strand's is hardly known for long.)
static const float kRoundDepth = 0.004;
static const float kRoundKnown = 4.0;  // one kept round it counts whole from here
static const float kRoundOwn = 2.0;    // what its own counts, against 1 for the one kept where it was
static const float kKnownWell = 0.15;  // a strand's light counts whole from here (a pixel that shows it: 1)

Texture2DMS<float4> g_albedo : register(t0);     // base colour, opacity
Texture2DMS<float4> g_normal : register(t1);     // normal as the G-buffer has it, draw ID
Texture2DMS<float> g_layer_depth : register(t2);
Texture2D<float> g_depth : register(t3);         // the scene's, with the game's own hair in it
Texture2D<float4> g_scene : register(t4);
Texture2D<float4> g_light[kLevels] : register(t5);  // hair: its light; the rest (level 0): its colour. a = depth
Texture2D<float> g_id[kLevels] : register(t11);     // the draw's ID, 0 where no hair is visible
Texture2D<float4> g_visible_albedo : register(t17);
Texture2D<float4> g_visible_normal : register(t18);
Texture2D<float4> g_kept_light[kKept] : register(t19);  // the frame before: light, how much of it there is
Texture2D<float2> g_kept_depth : register(t21);
Texture2D<float4> g_kept_back : register(t22);  // what is behind the hair times how often it is seen, and that
Texture2D<float2> g_velocity : register(t23);  // the game's: this frame's clip position less the last one's, 0 = none
// Resolve's for Finish. Where the game shows hair: the pixel put together, and what share of it lies behind the hair.
// Elsewhere: the hair's part of the pixel, and that share (no hair: 0 and 1).
Texture2D<float4> g_mixed : register(t24);
RWTexture2D<float4> g_out : register(u0);
RWTexture2D<float> g_out_id : register(u1);
RWTexture2D<float4> g_before_packed : register(u2);
RWTexture2D<float4> g_before_wide : register(u3);
RWTexture2D<float4> g_keep_light[kKept] : register(u4);
RWTexture2D<float2> g_keep_depth : register(u6);
RWTexture2D<float4> g_keep_back : register(u7);
RWTexture2D<float4> g_out_mixed : register(u8);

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

// At eight metres, kRoundDepth borrows light from strands 32 mm apart. That fills in the shadows between
// sunlit locks. With the game's 10 cm near plane, reverse Z times 24 keeps the portrait filter out to 2.4 m,
// then holds the depth ranges near 2.4 mm here and 9.6 mm round the pixel. Keep at least a quarter of the
// range for small heads where the camera jitter moves between strands every frame.
float HistoryScale(float depth) { return clamp(depth * 24.0, 0.25, 1.0); }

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

// A quadratic B-spline centred on the projected strand. The tap leaving the three-pixel window
// reaches zero just as the next one enters it. The three weights on each axis always sum to one.
float StrandWeight(float offset) {
  const float d = abs(offset);
  const float edge = max(1.5 - d, 0.0);
  return d < 0.5 ? 0.75 - d * d : 0.5 * edge * edge;
}

// Where the hair at a pixel was in the frame before, in pixels.
float2 Before(int2 q, float2 center) {
  const float2 stored = g_velocity[q];
  if (all(stored <= 0.0)) return center;
  const float2 moved = (stored - 32767.0 / 65535.0) / (0.499 * 0.5);
  return center - moved * float2(0.5, -0.5) * float2(g_size);
}

// How much of a light is no more than `most`.
float Within(float3 light, float most) { return min(1.0, most / max(Luminance(light), 1e-6)); }

// Two numbers of this pixel's in this frame, 0 to 1 (pcg3d; Jarzynski and Olano, "Hash Functions for GPU Rendering").
float2 Random(uint2 p) {
  uint3 v = uint3(p, g_noise) * 1664525u + 1013904223u;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  v ^= v >> 16;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  return float2(v.xy >> 8) / 16777216.0;
}

// Some character draws cover solid scenery too (the helicopter cabin). Inside a fully opaque
// patch there is no dithering to undo. Spreading single rays here would turn their noise into
// moving blotches before Ray Reconstruction sees it. Keep the usual blend at strand edges.
bool OpaquePatch(int2 p, float visible) {
  if (any(p < 1) || any(p + 1 >= int2(g_size))) return false;
  if (visible <= 0.0 || g_visible_albedo[p].a != 1.0 || g_normal.Load(p, 0).a != visible) return false;
  [unroll] for (int y = -1; y <= 1; ++y) {
    [unroll] for (int x = -1; x <= 1; ++x) {
      if (g_albedo.Load(p + int2(x, y), 0).a != 1.0) return false;
    }
  }
  return true;
}

// Each 8x8 group reads the same 5x5 neighbourhoods several times. Share the 12x12 source rectangle
// including the border. Keep the original depth here. The half float in g_light would merge fine layers.
static const int kBlock = 8;
static const int kTile = kBlock + 2 * kReach;
groupshared float4 tile_light[kTile * kTile];   // colour or illumination, depth
groupshared float4 tile_normal[kTile * kTile];  // unit normal, draw ID
groupshared float3 tile_base[kTile * kTile];
groupshared uint needs_tile;

// Every in-bounds pixel still writes its snapshot and clears its history, even on an empty tile.
// Those that need no more work still have to reach the group barriers and help fill the border.
bool PrepareHair(uint2 p, out float4 scene, out float own_id) {
  scene = 0;
  own_id = 0;
  if (any(p >= g_size)) return false;
  scene = g_out[p];
  if (g_snapshot_mask & 1) g_before_packed[p] = scene;
  if (g_snapshot_mask & 2) g_before_wide[p] = scene;
  own_id = g_id[0][p];
  if (g_debug == 3) {
    g_out[p] = float4((own_id > 0.0 ? 1.0 : 0.0).xxx, scene.a);
    return false;
  }
  g_keep_depth[p] = 0.0;
  if (g_later != 0) g_out_mixed[p] = own_id > 0.0 ? float4(scene.rgb, 0.0) : float4(0.0.xxx, 1.0);
  if (g_albedo.Load(p, 0).a <= 0.0) {  // no hair at all
    if (g_debug != 0) g_out[p] = float4(0.0.xxx, scene.a);
    return false;
  }

  if (g_noise != 0 && g_debug == 0 && OpaquePatch(p, own_id)) return false;
  return true;
}

[numthreads(kBlock, kBlock, 1)]
void Resolve(uint2 p : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
  float4 scene;
  float own_id;
  const bool active = PrepareHair(p, scene, own_id);
  if (lane == 0) needs_tile = 0;
  GroupMemoryBarrierWithGroupSync();
  if (active) InterlockedOr(needs_tile, 1u);
  GroupMemoryBarrierWithGroupSync();
  if (!needs_tile) return;

  const int2 local = int2(p % kBlock) + kReach;
  const int2 corner_pixel = int2(p) - local;
  for (uint i = lane; i < kTile * kTile; i += kBlock * kBlock) {
    const int2 q = clamp(corner_pixel + int2(i % kTile, i / kTile), 0, int2(g_size) - 1);
    const float3 n = normalize(g_visible_normal[q].xyz * 2.0 - 1.0 + 1e-5);
    tile_light[i] = float4(g_light[0][q].rgb, g_depth[q]);
    tile_normal[i] = float4(n, g_id[0][q]);
    tile_base[i] = Divisor(g_visible_albedo[q].rgb);
  }
  GroupMemoryBarrierWithGroupSync();
  if (!active) return;
  const int central = local.y * kTile + local.x;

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
  float known[kLayers];
  [unroll] for (k = 0; k < kLayers; ++k) lit[k] = base[k] = known[k] = 0.0;
  int2 nearest = p;
  float nearest_far = 1e9;
  float hidden[kLayers], open[kLayers];
  [unroll] for (k = 0; k < kLayers; ++k) hidden[k] = open[k] = 0.0;
  int x, y;
  [loop] for (y = -kReach; y <= kReach; ++y) {
    [loop] for (x = -kReach; x <= kReach; ++x) {
      const int2 q = int2(p) + int2(x, y);
      const int ti = central + y * kTile + x;
      if (any(q < 0) || any(q >= int2(g_size))) continue;
      const float3 there = tile_light[ti].rgb;
      const float there_depth = tile_light[ti].w, there_id = tile_normal[ti].w;
      const float near = exp(falloff * dot(float2(x, y), float2(x, y)));
      const float close = exp(-0.7 * dot(float2(x, y), float2(x, y)));
      // Count for all four layers together. Only distinct surfaces consume their counts below.
      const bool hide = there_id <= 0.0 && there_depth < own_depth;
      [unroll] for (k = 0; k < kLayers; ++k) {
        const bool showing = there_depth <= depth[k] * 1.0001;
        open[k] += showing ? close : 0.0;
        hidden[k] += hide && !showing ? close : 0.0;
      }
      if (there_id <= 0.0) continue;
      if (dot(float2(x, y), float2(x, y)) < nearest_far) {
        nearest_far = dot(float2(x, y), float2(x, y));
        nearest = q;
      }
      const float3 lie = tile_normal[ti].xyz;
      const float3 painted = tile_base[ti];
      [unroll] for (k = 0; k < kLayers; ++k) {
        if (!own_surface[k] || id[k] != there_id) continue;
        const float apart = Apart(there_depth, depth[k]);
        const float w = near * exp(-apart / g_depth_tolerance) * pow(saturate(dot(lie, normal[k])), g_normal_power);
        lit[k] += there * painted * w;
        base[k] += painted * w;
        known[k] += w;
      }
    }
  }

  // What the frame before kept of the four pixels round where this one's hair was.
  float4 kept[4 * kKept];
  float kept_depth[4 * kKept], kept_near[4 * kKept];
  float4 kept_back = 0.0;
  float kept_back_near = 0.0;
  const float2 unmoved = Before(nearest, float2(p) + 0.5) - 0.5;
  const float motion_depth = kKeptDepthMoved * length(unmoved - float2(p));
  const float2 before = unmoved + g_jitter_back;
  const bool keeping = g_history > 0.0 && nearest_far < 1e9;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const int2 corner = int2(floor(before)) + int2(i & 1, i >> 1);
    const float2 share = 1.0 - abs(float2(corner) - before);
    const bool in_view = keeping && all(corner >= 0) && all(corner < int2(g_size));
    const float2 depths = in_view ? g_kept_depth[corner] : 0.0;
    if (depths.x > 0.0) {
      kept_back += g_kept_back[corner] * share.x * share.y;
      kept_back_near += share.x * share.y;
    }
    [unroll] for (k = 0; k < kKept; ++k) {
      kept[i * kKept + k] = in_view ? g_kept_light[k][corner] : 0.0;
      kept_depth[i * kKept + k] = depths[k];
      kept_near[i * kKept + k] = share.x * share.y;
    }
  }
  // And of those round it, for the light it is shown with.
  float4 round_light[kLayers];
  [unroll] for (k = 0; k < kLayers; ++k) round_light[k] = 0.0;
  if (keeping) {
    const int2 was = int2(floor(before + 0.5));
    [loop] for (y = -1; y <= 1; ++y) {
      [loop] for (x = -1; x <= 1; ++x) {
        const int2 q = was + int2(x, y);
        if (any(q < 0) || any(q >= int2(g_size))) continue;
        const float2 depths = g_kept_depth[q];
        // Preserve the total weight of the old 3x3 Gaussian, (1 + 2 * exp(-0.5)) squared.
        const float2 offset = float2(q) - before;
        const float near = 4.89764 * StrandWeight(offset.x) * StrandWeight(offset.y);
        [unroll] for (uint j = 0; j < kKept; ++j) {
          if (depths[j] <= 0.0) continue;
          const float4 there = g_kept_light[j][q];
          const float counts = near * min(there.a / kRoundKnown, 1.0);
          [unroll] for (k = 0; k < kLayers; ++k) {
            const float weight = exp(-Apart(depths[j], depth[k]) / (kRoundDepth * HistoryScale(depth[k])));
            round_light[k] += float4(there.rgb, 1.0) * (counts * weight);
          }
        }
      }
    }
  }
  float4 keep[kKept];
  float2 keep_depth = 0.0;
  [unroll] for (k = 0; k < kKept; ++k) keep[k] = 0.0;

  float3 color = 0.0, light_sum = 0.0, unknown = 0.0;
  float unknown_share = 0.0;
  uint unknown_layer = 0;
  float covered = 0.0, weight = 0.0, last = own_depth + 1.0;
  [unroll] for (k = 0; k < kLayers; ++k) {
    if (!own_surface[k]) continue;
    const float shown = own_id <= 0.0 ? (depth[k] < own_depth ? 0.0 : 1.0)
                                      : (hidden[k] > 0.0 ? open[k] / (open[k] + hidden[k]) : 1.0);
    const float share = albedo[k].a * shown - covered;
    if (share <= 0.0) continue;
    covered += share;
    last = min(last, depth[k]);
    // This frame's light by how much of it there is, and the kept one by how much went into it.
    const float scale = HistoryScale(depth[k]);
    const float same_depth = min(kKeptDepth * scale + motion_depth, kKeptDepthMost);
    float3 past = 0.0;
    float past_near = 1e-6, past_known = 0.0;
    [unroll] for (uint j = 0; j < 4 * kKept; ++j) {
      if (kept_depth[j] <= 0.0) continue;
      const float n = kept_near[j] * exp(-Apart(kept_depth[j], depth[k]) / same_depth);
      past += kept[j].rgb * n;
      past_known += kept[j].a * n;
      past_near += n;
    }
    const float now = Luminance(base[k]) > 1e-3 ? known[k] : 0.0;
    const float sum = now + past_known;
    const float3 l = sum > 1e-3 ? ((now > 0.0 ? lit[k] / base[k] : 0.0) * now + past / past_near * past_known) / sum
                                : 0.0;
    const uint slot = keep_depth.x > 0.0 ? 1 : 0;
    // At a distance rely less on old light and on nearby strands, while keeping their help for thin edges.
    keep[slot] = float4(l, min(sum, g_history * scale));
    if (slot == 0) keep_depth.x = depth[k];
    else keep_depth.y = depth[k];
    const float own = kRoundOwn / scale * saturate(sum / kKnownWell);
    const float3 shown_light = (l * own + round_light[k].rgb) / max(own + round_light[k].a, 1e-6);
    const float trust = saturate((sum + round_light[k].a) / kKnownWell);
    color += share * trust * Divisor(albedo[k].rgb) * shown_light;
    light_sum += share * trust * shown_light;
    weight += share * trust;
    if (trust < 1.0) {
      unknown += share * (1.0 - trust) * Divisor(albedo[k].rgb);
      unknown_share += share * (1.0 - trust);
      unknown_layer = k;
    }
  }
  // Strands whose light is hardly known are lit as the others at this pixel are; only without any, as their wider
  // surroundings. (Those for every such strand put sunlit dashes on hair in the shade, and flashes at its edge.)
  if (unknown_share > 0.0) {
    float4 others = float4(light_sum, weight);
    if (weight < 0.02) others = FarLight(p, id[unknown_layer], depth[unknown_layer]);
    if (others.w > 0.0) {
      color += unknown * others.rgb / others.w;
      light_sum += unknown_share * others.rgb / others.w;
      weight += unknown_share;
    }
  }
  // What lies behind the hair, at the pixel itself and those round it, and how much of them show it.
  float4 back = 0.0;
  float seen = 0.0;
  // Of one pixel round it, what is over the usual; and how many of them show what lies behind. (One bright pixel among
  // deep hair must not go to all round it: those copies are a spot again.)
  float4 single = 0.0;
  const float2 random = Random(p);
  const float left = 1.0 - covered;
  if (left > 0.002) {
    const float farther = last * (1.0 - 1e-5);
    float all_round = 0.0, most = 1e30;
    if (g_noise != 0) {
      const bool known_before = kept_back_near > 0.01 && kept_back.a > 1e-5;
      float roots = 0.0, there_all = 0.0, draw = random.x;
      [loop] for (y = -kReach; y <= kReach; ++y) {
        [loop] for (x = -kReach; x <= kReach; ++x) {
          const int2 q = int2(p) + int2(x, y);
          const int ti = central + y * kTile + x;
          if (any(q < 0) || any(q >= int2(g_size))) continue;
          const float w = exp(-0.7 * dot(float2(x, y), float2(x, y)));
          all_round += w;
          if (tile_light[ti].w >= farther || tile_normal[ti].w > 0.0) continue;
          const float3 there = tile_light[ti].rgb;
          there_all += w;
          roots += w * sqrt(max(Luminance(there), 0.0));
          // One of them, each as likely as it counts.
          const float takes = w / there_all;
          if (draw < takes) {
            single.rgb = there;
            draw /= takes;
          } else {
            draw = (draw - takes) / max(1.0 - takes, 1e-6);
          }
        }
      }
      const float before_counts = kUsualKept * all_round;
      if (known_before) roots += before_counts * sqrt(max(Luminance(kept_back.rgb / kept_back.a), 0.0));
      roots /= there_all + before_counts;
      most = kUsual * roots * roots;
      single = float4(single.rgb * (1.0 - Within(single.rgb, most)), there_all / max(all_round - 1.0, 1e-3));
      all_round = 0.0;
    }
    [loop] for (y = -kReach; y <= kReach; ++y) {
      [loop] for (x = -kReach; x <= kReach; ++x) {
        const int2 q = int2(p) + int2(x, y);
        const int ti = central + y * kTile + x;
        if (any(q < 0) || any(q >= int2(g_size))) continue;
        const float w = exp(-0.7 * dot(float2(x, y), float2(x, y)));
        all_round += w;
        // (Hair round it is none of what lies behind: any at this pixel is in its layers.)
        if (tile_light[ti].w >= farther || tile_normal[ti].w > 0.0) continue;
        const float3 there = tile_light[ti].rgb;
        back += float4(there * Within(there, most), 1.0) * w;
      }
    }
    back /= all_round;
    seen = back.a;
    if (kept_back_near > 0.01) {  // (how often it was seen before this frame, which might be the one in hundreds)
      kept_back /= kept_back_near;
      seen = kept_back.a;
      back = lerp(kept_back, back, kBackShare);
    }
  }
  g_keep_back[p] = back;
  g_keep_light[0][p] = keep[0];
  g_keep_light[1][p] = keep[1];
  g_keep_depth[p] = keep_depth;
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
  const float shows = back.a > 1e-5 ? min(left, kBackMost * seen) : 0.0;
  if (g_later != 0 && own_id <= 0.0) {
    g_out_mixed[p] = float4(color, shows) / (weight + shows);
    return;
  }
  if (shows > 0.0) {
    color += shows * (own_id <= 0.0 ? scene.rgb : back.rgb / back.a);
    weight += shows;
  }
  color /= weight;
  if (own_id > 0.0 && random.y < min(shows / weight, single.a)) color += single.rgb;
  g_out[p] = float4(color, scene.a);
  if (g_later != 0) g_out_mixed[p] = float4(color, shows / weight);
}

// Pixels farther off, for what glass does to what is behind the hair (and smoke to the hair) where none round a pixel
// tells. Beside one that does they count for hardly anything.
static const uint kFar = 16;
static const int2 kFarOffsets[kFar] = {
    int2(5, 0),  int2(-5, 0),  int2(0, 5),   int2(0, -5),   int2(4, 4),  int2(-4, 4), int2(4, -4), int2(-4, -4),
    int2(12, 5), int2(-12, 5), int2(12, -5), int2(-12, -5), int2(5, 12), int2(-5, 12), int2(5, -12), int2(-5, -12)};

// With everything see-through drawn: g_scene is the lit scene with it, t22 what Resolve took to be behind the hair (if
// anything is kept).
[numthreads(8, 8, 1)]
void Finish(uint2 p : SV_DispatchThreadID) {
  if (any(p >= g_size)) return;
  const float4 mixed = g_mixed[p];
  const bool hair = g_id[0][p] > 0.0;
  if (hair ? mixed.a <= 0.0 : mixed.a >= 1.0) return;
  const float4 scene = g_scene[p];
  const float own_depth = g_light[0][p].a;
  float4 front = 0.0;           // what was drawn before the hair round it
  float3 before = 0.0, after = 0.0;  // what lies behind it, without and with what was drawn there
  float behind = 0.0;
  for (int y = -kReach; y <= kReach; ++y) {
    for (int x = -kReach; x <= kReach; ++x) {
      const int2 q = int2(p) + int2(x, y);
      if (any(q < 0) || any(q >= int2(g_size))) continue;
      const float w = exp(-0.7 * dot(float2(x, y), float2(x, y)));
      const float4 there = g_light[0][q];
      if (g_id[0][q] > 0.0) {
        front += float4(g_scene[q].rgb - g_mixed[q].rgb, 1.0) * w;
      } else if (there.a < own_depth) {
        before += there.rgb * w;
        after += g_scene[q].rgb * w;
        behind += w;
      }
    }
  }
  for (uint i = 0; i < kFar; ++i) {
    const int2 q = int2(p) + kFarOffsets[i];
    if (any(q < 0) || any(q >= int2(g_size))) continue;
    const float w = i < 8 ? 1e-3 : 1e-4;
    const float4 there = g_light[0][q];
    if (g_id[0][q] > 0.0) {
      front += float4(g_scene[q].rgb - g_mixed[q].rgb, 1.0) * w;
    } else if (there.a < own_depth) {
      before += there.rgb * w;
      after += g_scene[q].rgb * w;
      behind += w;
    }
  }
  if (!hair) {
    const float3 before_hair = front.a > 0.0 ? front.rgb / front.a : 0.0;
    g_out[p] = float4(max(mixed.rgb + mixed.a * scene.rgb + (1.0 - mixed.a) * before_hair, 0.0), scene.a);
    return;
  }
  if (behind <= 0.0) return;
  before /= behind;
  // What was drawn before the hair is on this pixel whole already.
  after = max(after / behind - (scene.rgb - mixed.rgb), 0.0);
  const float4 kept = g_kept_back[p];
  const float3 back = kept.a > 1e-5 ? kept.rgb / kept.a : before;
  // As a tint where it takes light away, so that no more goes than there is; added where it gives some.
  const float3 change = back * (min(after / max(before, 1e-6), 1.0) - 1.0) + max(after - before, 0.0);
  g_out[p] = float4(max(scene.rgb + mixed.a * change, 0.0), scene.a);
}
