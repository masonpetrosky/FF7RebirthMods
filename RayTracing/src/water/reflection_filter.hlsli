// SPDX-License-Identifier: MIT

#if !ACCUMULATE
// The game form: half4 a pixel of the SSR texture; out_pitch its pixels a row (low 16 bits) and its rows (high 16).
RWByteAddressBuffer Output : register(u1);
#endif

// The filter ("Reflections in motion", B; Lumen's and NRD's way): where a pixel's history holds fewer rays than the
// target, its R the mean of its neighbours' on its surface, kFilterTaps of them on a golden-angle spiral turned at
// random a pixel and frame, within a radius growing with its roughness (the reflection's own blur: FilterBase) and as
// the root of how many rays short it is; each taken by how near its point lies to the pixel's plane (the histories'
// tolerance), how alike its normal (the closer the smoother the pixel) and its roughness, times its own sum of w (the
// ratio of sums over the neighbourhood: a neighbour with more rays counts more).
static const uint kFilterTaps = 24;
static const float kFilterMaxRadius = 24;  // pixels

float FilterBase(float roughness) { return lerp(1.0, 6.0, smoothstep(0.05, 0.6, roughness)); }

// The near plane's point through the centre of pixel `offset` of the view rect (reverse Z: device depth 1). It is affine
// in the pixel, so the taps step from the pixel's own by its two gradients (an unprojection a tap cost a third of the
// filter).
float3 NearPoint(int2 offset) { return SurfaceAt(int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset, 1.0); }

[numthreads(8, 8, 1)] void Filter(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect)) return;
  const uint read_at = HistoryAt(WriteParity());
  const History h = UnpackHistory(WorkBuf.Load4(read_at + ReflectIndex(id.xy) * 16));
#if !ACCUMULATE
  // The RR form: the specular hit distance (rays_and_frame's low 16 bits the rows' pitch in floats, 0: none), a float
  // a pixel in rows after the SSR texture's (512-byte aligned), which RecordResolve copies into its R32_FLOAT texture
  // for Ray Reconstruction: this frame's first hit distance where the pixel traced, kNoHit at the sky and elsewhere.
  const uint hit_pitch = rays_and_frame & 0xFFFFu;
  if (hit_pitch != 0) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const uint hit_at = (((out_pitch & 0xFFFFu) * (out_pitch >> 16) * 8 + 511) & ~511u);
    const float hit = Worked() && h.distance > 0 && h.traced ? asfloat(WorkBuf.Load(HitAt() + ReflectIndex(id.xy) * 4))
                                                             : kNoHit;
    if (pixel.x < hit_pitch && pixel.y < (out_pitch >> 16)) Output.Store(hit_at + (pixel.y * hit_pitch + pixel.x) * 4, asuint(hit));
  }
#endif
  if (!Worked()) return;  // the output keeps what it holds (the game's SSR)
  if (!(h.distance > 0)) return;  // the sky
  float3 sum = h.r * h.w;
  float weights = h.w, sky = h.sky * h.w;
  const float target = FilterTarget();
  if (target > 0 && h.rays < target) {
    const float radius = min(FilterBase(h.roughness) * sqrt(target / max(h.rays, 1.0)), kFilterMaxRadius);
    const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
    const float3 near = NearPoint(int2(id.xy)), near_x = NearPoint(int2(id.xy) + int2(1, 0)) - near,
                 near_y = NearPoint(int2(id.xy) + int2(0, 1)) - near;
    const float3 p = camera + normalize(near - camera) * h.distance;
    const float tolerance = kHistoryShare * h.distance + kHistoryFloor;
    const float sharpness = lerp(64.0, 4.0, saturate(h.roughness / 0.6));
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xF11Eu)));
    const float turn = Random(state) * 6.2831853;
    [loop] for (uint i = 0; i < kFilterTaps; ++i) {
      const float r = radius * sqrt((i + 0.5) / kFilterTaps), angle = turn + i * 2.39996323;
      const int2 q = int2(id.xy) + int2(round(r * float2(cos(angle), sin(angle))));
      if (any(q < 0) || any(q >= int2(rect)) || all(q == int2(id.xy))) continue;
      const History g = UnpackHistory(WorkBuf.Load4(read_at + ReflectIndex(uint2(q)) * 16));
      if (!(g.distance > 0) || !(g.w > 0)) continue;
      const int2 step = q - int2(id.xy);
      const float3 q_near = near + near_x * step.x + near_y * step.y;
      const float plane = abs(dot(camera + normalize(q_near - camera) * g.distance - p, h.n));
      const float k = saturate(1 - plane / tolerance) * pow(saturate(dot(g.n, h.n)), sharpness) *
                      saturate(1 - abs(g.roughness - h.roughness) * 8) * g.w;
      sum += k * g.r;
      sky += k * g.sky;
      weights += k;
    }
  }
  if (!(weights > 0)) return;  // nothing known here: the output keeps the game's
  const float3 r = sum / weights;
  const float f = sky / weights;
#if ACCUMULATE
  // The tests' form: R with the pixel's own sum of w (their sums over frames the ratio Trace converges to), a token
  // weight where it has none (its R its neighbours': a frame read alone still shows it).
  const float own = h.w > 0 ? h.w : 1e-6;
  AddReflection(id.xy, float4(r * own, own));
#else
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint pitch = out_pitch & 0xFFFFu, rows = out_pitch >> 16;
  const float3 c = min(r * pre_exposure, 60000);
  const float alpha = SkyToComposite() ? 2 + saturate(f) : 2;
  if (pixel.x < pitch && pixel.y < rows)  // a view rect past the texture: its pixels there not written
    Output.Store2((pixel.y * pitch + pixel.x) * 8,
                  uint2(f32tof16(c.r) | (f32tof16(c.g) << 16), f32tof16(c.b) | (f32tof16(alpha) << 16)));
#endif
}
