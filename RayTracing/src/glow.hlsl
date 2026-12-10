// Stage 7 item 6 (docs/plan.md): light from what glows. Each frame, at the ambient light's dispatch, the props of the
// frame's scene whose section glows (stage 4's learned glow, SectionAlbedo +32: absolute nits) are found here and cut
// into pieces, each a light with the shape of what it covers; the CPU reads them back some frames later (src/glow.cpp)
// and keeps them as lights the lamps' way.
//   Clear      (1):   the header: nothing found, no piece made, the find's stamp.
//   GlowFind   (64):  a thread a character or prop slot of the scene (`slots` of them from its first, `environment`):
//                     an active prop instance with a mesh record whose section's glow is at least `min_nits`
//                     (luminance) and whose triangles (BatchInstances: the contribution to the hit group index over 1)
//                     lie in the soup goes into the found list (bit 31 of its slot: a cut-out material, two-sided). A
//                     character's instance (its contribution's bit 0) is not taken: it moves, and its glow keeps the
//                     capped ray.
//   GlowPieces (256): a group a found instance, its triangles placed by the instance's transform (translated world, as
//                     the TLAS has them; one with a corner not finite, inactive, left out). An instance whose box's
//                     half diagonal is within split_radius is one piece; a larger one is cut by a grid of cells
//                     piece_size cm at least, FF7RT_GLOW_CELLS of them at most: each triangle cut into parts (Cut: a
//                     grid of 4^k, k from its longest side over the cell's, at most 4, or a needle's strips across its
//                     longest side), a part in the cell of its centre. A piece is a cell's parts: the centroid of their
//                     area, their farthest corner from it, their axis (the eigenvector of their normals' second moment
//                     whose eigenvalue stands apart most: a flat piece's normal, a tube's length) and the area their
//                     front faces show along the axis, against it and, the mean round it, across it, and its box: the
//                     bounds of the surface in its cell, a margin out (the cells part the instance's box, its outer
//                     sides FF7RT_GLOW_BOX_MARGIN out: glow_lights.hlsli takes a hit on the section as a piece's where
//                     it is in the piece's box and draws its directions in the box, so a cell's sphere and box hold
//                     what of the surface is in the cell: a part across a side of its cell reaches the sphere and the
//                     box of each cell its own box meets). The group shares its triangles' parts out among its lanes
//                     (AddParts).
//                     Sums in groupshared fixed point (2^24 the instance's area), a lane's run of one cell's parts
//                     summed before it is added. Each piece open on every side until GlowOpen (glow_open.hlsl) looks.
// Bindings (src/glow.cpp): the scene's instance descriptions t0 (from its first), the mesh records t1 (alpha.hlsli),
// the albedo records t2 (albedo.hlsli), SectionAlbedo t3, the soup t4 (36 bytes a triangle, mesh space), the work
// buffer u0 (glow_shared.h), the View b1, the constants b0.
// SPDX-License-Identifier: MIT

#include "glow_shared.h"
#include "view_layout.h"

ByteAddressBuffer Instances : register(t0);
ByteAddressBuffer Records : register(t1);
ByteAddressBuffer AlbedoRecords : register(t2);
ByteAddressBuffer SectionAlbedo : register(t3);
ByteAddressBuffer Soup : register(t4);
RWByteAddressBuffer Work : register(u0);
cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0) {
  uint environment;     // the scene's first character or prop instance
  uint slots;           // how many character and prop slots it has
  uint alpha_records;   // the mesh records (alpha.hlsli's alpha_records)
  uint section_slots;   // SectionAlbedo's slots
  uint soup_triangles;  // the soup's size in triangles
  float min_nits;       // a section glows from this luminance on (absolute nits)
  uint max_found;       // FF7RT_GLOW_MAX_FOUND
  uint frame;           // the find's stamp
  uint max_pieces;      // FF7RT_GLOW_MAX_PIECES
  float split_radius;   // cm: an instance whose box's half diagonal is within it is one piece
  float piece_size;     // cm: the cells' least side
  float min_share;      // a piece with less of its instance's area is left out
};

static const uint kAlphaNoRecord = 0x800000u;  // alpha.hlsli: an instance with no mesh record
static const uint kAlbedoKindSection = 2;      // albedo.hlsli: a record's top two bits
static const uint kSectionBytes = 64, kSectionGlowAt = 32;
static const float3 kLum = float3(0.2126, 0.7152, 0.0722);
static const float kPi = 3.14159265;

[numthreads(1, 1, 1)] void Clear() {
  Work.Store4(0, uint4(0, frame, 0, 0));
}

[numthreads(64, 1, 1)] void GlowFind(uint3 id : SV_DispatchThreadID) {
  if (id.x >= slots) return;
  const uint at = (environment + id.x) * 64;
  const uint4 tail = Instances.Load4(at + 48);  // InstanceID | mask << 24, contribution | flags << 24, the BLAS
  if ((tail.x >> 24) == 0 || (tail.z | tail.w) == 0) return;  // inactive: never hit
  const uint contribution = tail.y & 0xFFFFFFu;
  if ((contribution & 1u) != 0) return;  // a character's
  const uint triangles = contribution >> 1;
  const uint record = tail.x & 0xFFFFFFu;
  if ((record & kAlphaNoRecord) != 0 || record >= alpha_records || triangles == 0) return;
  const uint albedo = AlbedoRecords.Load(record * 4);
  const uint slot = albedo & 0x3FFFFFFFu;
  if ((albedo >> 30) != kAlbedoKindSection || slot >= section_slots) return;
  const float4 glow = asfloat(SectionAlbedo.Load4(slot * kSectionBytes + kSectionGlowAt));
  if (!(glow.w > 0) || !(dot(glow.rgb, kLum) >= min_nits)) return;
  const uint2 words = Records.Load2(record * 8);  // its first soup triangle, its mask record (alpha.hlsli)
  if (words.x >= soup_triangles || triangles > soup_triangles - words.x) return;
  const uint cut_out = (words.y >> 30) == 3 ? 1u : 0u;  // a masked material: two-sided, as the scene's rays take it
  uint n;
  Work.InterlockedAdd(0, 1, n);
  if (n < max_found) Work.Store4(FF7RT_GLOW_FOUND_AT + n * 16, uint4(id.x, slot | cut_out << 31, words.x, triangles));
}

// --- GlowPieces ---

#define FF7RT_GLOW_PIECE_LANES 256  // GlowPieces' group (session 110: 64 took 0.028 ms on 9367's discs)
groupshared float4 g_reduce[FF7RT_GLOW_PIECE_LANES];
groupshared uint g_scan[FF7RT_GLOW_PIECE_LANES];  // AddParts' sums of a chunk's triangles' parts
groupshared float4 g_cut[4 * FF7RT_GLOW_PIECE_LANES];  // AddParts: a chunk's triangles cut (Cut)
// A cell's sums, kCellWords words: its area; its parts' centres in the box (0-1 each way), its vector area, its
// normals' second moment (xx, yy, zz, xy, xz, yz), each times the part's area; then what it shows along its axis,
// against it and across it; its radius (cm, a float's bits).
groupshared int g_cell[FF7RT_GLOW_CELLS * 17];
groupshared float3 g_axis[FF7RT_GLOW_CELLS], g_centre[FF7RT_GLOW_CELLS];
// Each cell's box (Tighten): the bounds of the parts that meet it, clipped to it, in 16-bit fractions of its side: the
// least x, y and z, then the most.
groupshared uint g_tight[FF7RT_GLOW_CELLS * 6];
static const uint kArea = 0, kCentre = 1, kVector = 4, kMoment = 7, kToward = 13, kAgainst = 14, kAcross = 15,
                  kRadius = 16, kCellWords = 17;
static const float kFixed = 16777216.0;  // 2^24: the instance's area

float4 GroupSum(float4 v, uint lane) {
  g_reduce[lane] = v;
  GroupMemoryBarrierWithGroupSync();
  [unroll] for (uint s = FF7RT_GLOW_PIECE_LANES / 2; s > 0; s >>= 1) {
    if (lane < s) g_reduce[lane] += g_reduce[lane + s];
    GroupMemoryBarrierWithGroupSync();
  }
  const float4 sum = g_reduce[0];
  GroupMemoryBarrierWithGroupSync();
  return sum;
}

float4 GroupMin(float4 v, uint lane) {
  g_reduce[lane] = v;
  GroupMemoryBarrierWithGroupSync();
  [unroll] for (uint s = FF7RT_GLOW_PIECE_LANES / 2; s > 0; s >>= 1) {
    if (lane < s) g_reduce[lane] = min(g_reduce[lane], g_reduce[lane + s]);
    GroupMemoryBarrierWithGroupSync();
  }
  const float4 least = g_reduce[0];
  GroupMemoryBarrierWithGroupSync();
  return least;
}

bool Finite(float3 v) {
  return all(abs(v) < 1e30);  // (false for NaN and the infinities)
}

// A triangle's corners (translated world) by the instance's rows; false where one is not finite (inactive).
bool Corners(uint index, float4 r0, float4 r1, float4 r2, out float3 w0, out float3 w1, out float3 w2) {
  const uint base = index * 36;
  const float3 m0 = asfloat(Soup.Load3(base)), m1 = asfloat(Soup.Load3(base + 12)), m2 = asfloat(Soup.Load3(base + 24));
  const float3 t = float3(r0.w, r1.w, r2.w);
  w0 = float3(dot(r0.xyz, m0), dot(r1.xyz, m0), dot(r2.xyz, m0)) + t;
  w1 = float3(dot(r0.xyz, m1), dot(r1.xyz, m1), dot(r2.xyz, m1)) + t;
  w2 = float3(dot(r0.xyz, m2), dot(r1.xyz, m2), dot(r2.xyz, m2)) + t;
  return Finite(m0) && Finite(m1) && Finite(m2) && Finite(w0) && Finite(w1) && Finite(w2);
}

// The axis of a piece from its normals' second moment over its area (d: xx, yy, zz; o: xy, xz, yz): the eigenvector of
// the eigenvalue that stands apart most from the other two (the trigonometric solution of the symmetric 3 x 3, the
// vector across two rows of M - lI); +z where the three are one.
float3 Axis(float3 d, float3 o) {
  const float q = (d.x + d.y + d.z) / 3;
  const float3 dq = d - q;
  const float p2 = dot(dq, dq) + 2 * dot(o, o);
  if (!(p2 > 1e-10)) return float3(0, 0, 1);
  const float p = sqrt(p2 / 6);
  const float3 bd = dq / p, bo = o / p;  // B = (M - qI) / p
  const float det = bd.x * (bd.y * bd.z - bo.z * bo.z) - bo.x * (bo.x * bd.z - bo.z * bo.y) +
                    bo.y * (bo.x * bo.z - bd.y * bo.y);
  const float phi = acos(clamp(det / 2, -1.0, 1.0)) / 3;
  const float l1 = q + 2 * p * cos(phi), l3 = q + 2 * p * cos(phi + 2 * kPi / 3), l2 = 3 * q - l1 - l3;
  const float l = l1 - l2 >= l2 - l3 ? l1 : l3;
  const float3 a0 = float3(d.x - l, o.x, o.y), a1 = float3(o.x, d.y - l, o.z), a2 = float3(o.y, o.z, d.z - l);
  const float3 c01 = cross(a0, a1), c02 = cross(a0, a2), c12 = cross(a1, a2);
  float3 v = c01;
  float nv = dot(c01, c01);
  if (dot(c02, c02) > nv) {
    v = c02;
    nv = dot(c02, c02);
  }
  if (dot(c12, c12) > nv) {
    v = c12;
    nv = dot(c12, c12);
  }
  return nv > 1e-24 ? v * rsqrt(nv) : float3(0, 0, 1);
}

// The grid of an instance's box (its least corner `low`, its `extent`): cells of `size` cm along each axis, dims of
// them.
struct Grid {
  float3 low, extent;
  float size;
  uint3 dims;
  bool cut;  // more than one cell: triangles cut into parts
};

uint CellOf(Grid g, float3 p) {
  const int3 c = clamp(int3(floor((p - g.low) / g.size)), 0, int3(g.dims) - 1);
  return uint(c.x) + g.dims.x * (uint(c.y) + g.dims.y * uint(c.z));
}

// The bounds `lo`-`hi` (translated world) of a part that meets the cell `cell`, clipped to the cell, into its box.
void Tighten(Grid g, uint cell, float3 lo, float3 hi) {
  const uint3 at3 = uint3(cell % g.dims.x, (cell / g.dims.x) % g.dims.y, cell / (g.dims.x * g.dims.y));
  const float3 base = g.low + float3(at3) * g.size;
  const uint3 a = uint3(floor(saturate((lo - base) / g.size) * 65535));
  const uint3 b = uint3(ceil(saturate((hi - base) / g.size) * 65535));
  const uint at = cell * 6;
  InterlockedMin(g_tight[at], a.x);
  InterlockedMin(g_tight[at + 1], a.y);
  InterlockedMin(g_tight[at + 2], a.z);
  InterlockedMax(g_tight[at + 3], b.x);
  InterlockedMax(g_tight[at + 4], b.y);
  InterlockedMax(g_tight[at + 5], b.z);
}

// A triangle's grid parts a side: 2^k, k from its longest side over the cells' (1 uncut).
uint PartsASide(Grid g, float longest) {
  if (!g.cut) return 1;
  return 1u << uint(clamp(ceil(log2(max(longest / g.size, 1.0))), 0.0, 4.0));
}

// A part of a triangle cut n a side (barycentric rows i, columns j; `up` or the one turned down beside it): its
// corners.
void PartCorners(float3 w0, float3 e1, float3 e2, uint n, uint i, uint j, bool up, out float3 c0, out float3 c1,
                 out float3 c2) {
  const float s = 1.0 / n;
  if (up) {
    c0 = w0 + e1 * (i * s) + e2 * (j * s);
    c1 = w0 + e1 * ((i + 1) * s) + e2 * (j * s);
    c2 = w0 + e1 * (i * s) + e2 * ((j + 1) * s);
  } else {
    c0 = w0 + e1 * ((i + 1) * s) + e2 * (j * s);
    c1 = w0 + e1 * ((i + 1) * s) + e2 * ((j + 1) * s);
    c2 = w0 + e1 * (i * s) + e2 * ((j + 1) * s);
  }
}

// A triangle as AddParts cuts it, from the corner its longest and shortest sides meet at (w0; e1 its longest side
// from there, e2 its shortest): a grid of side^2 parts (PartsASide, PartCorners) or, a needle's (its shortest side
// half a cell or less) where that makes fewer, `side` strips across its longest side, each half a cell long at most
// and split in two (the last a triangle). (Capture 8760's long thin props, 8.5 m across, had each long triangle cut
// into the grid's 256 parts, each part as long as a cell: their groups took 0.06 ms; as strips, 63 parts, each half
// as long.)
struct Cut {
  float3 w0, e1, e2;
  float3 n;     // its front side's normal
  float share;  // its share of the instance's area
  uint side;    // the grid's parts a side, or the strips
  bool strips;
};

uint CutParts(Cut c) {
  return c.strips ? 2 * c.side - 1 : c.side * c.side;
}

// Triangle `index` cut; false where it has no area or a corner is not finite (inactive).
bool CutOf(uint index, float4 r0, float4 r1, float4 r2, Grid g, float inv_area, out Cut c) {
  c = (Cut)0;
  float3 w0, w1, w2;
  if (!Corners(index, r0, r1, r2, w0, w1, w2)) return false;
  // Its front side's normal: the instances' winding is counter-clockwise (draws.hpp, kFrontCounterClockwise), so the
  // corners' cross product points behind the face (into every closed glowing mesh of capture 9367, the census).
  const float3 cr = cross(w2 - w0, w1 - w0);
  const float len = length(cr);
  if (!(len > 0)) return false;
  c.n = cr / len;
  c.share = 0.5 * len * inv_area;
  // The corner across its middle side: there its longest and shortest sides meet.
  const float a = length(w1 - w0), b = length(w2 - w1), d = length(w0 - w2);
  float3 o = w0, p = w1, q = w2;  // w1-w2 the middle side: w0
  if (a >= min(b, d) && a <= max(b, d)) {  // w0-w1: w2
    o = w2;
    p = w0;
    q = w1;
  } else if (d >= min(a, b) && d <= max(a, b)) {  // w2-w0: w1
    o = w1;
    p = w2;
    q = w0;
  }
  c.w0 = o;
  c.e1 = p - o;
  c.e2 = q - o;
  if (dot(c.e1, c.e1) < dot(c.e2, c.e2)) {
    const float3 t = c.e1;
    c.e1 = c.e2;
    c.e2 = t;
  }
  const float longest = length(c.e1);
  c.side = PartsASide(g, longest);
  if (g.cut && length(c.e2) <= 0.5 * g.size) {
    const uint m = 1u << uint(clamp(ceil(log2(max(longest / (0.5 * g.size), 1.0))), 0.0, 7.0));
    if (2 * m - 1 < c.side * c.side) {
      c.side = m;
      c.strips = true;
    }
  }
  return true;
}

// Part `at` of a cut triangle: its corners and its share of the instance's area. The grid's in rows across e1 (row i
// from part i (2 n - i) on), each along e2; a needle's strip s of m (from e1 at s / m to (s + 1) / m) is its half on
// e2's side (corners at s / m on e1 and on the third side, (s + 1) / m on the third side; its share (m - s) / m^2)
// and then the other ((m - s - 1) / m^2; none in the last strip).
void CutPart(Cut c, uint at, out float3 c0, out float3 c1, out float3 c2, out float share) {
  if (c.strips) {
    const uint m = c.side, s = at >> 1;
    const bool outer = (at & 1) == 0;
    const float a0 = float(s) / m, a1 = float(s + 1) / m;
    const float3 near0 = c.w0 + c.e1 * a0, far1 = c.w0 + c.e1 * a1 + c.e2 * (1 - a1);
    c0 = near0;
    c1 = outer ? far1 : c.w0 + c.e1 * a1;
    c2 = outer ? c.w0 + c.e1 * a0 + c.e2 * (1 - a0) : far1;
    share = c.share * float(outer ? m - s : m - s - 1) / float(m * m);
  } else {
    const uint n = c.side;
    uint i = uint(max(floor(n - sqrt(float(n * n - at))), 0.0));
    if ((i + 1) * (2 * n - i - 1) <= at) ++i;  // (the square root a little off)
    if (i * (2 * n - i) > at) --i;
    const uint in_row = at - i * (2 * n - i);
    PartCorners(c.w0, c.e1, c.e2, n, i, in_row >> 1, (in_row & 1) == 0, c0, c1, c2);
    share = c.share / float(n * n);
  }
}

void StoreCut(uint k, Cut c) {
  g_cut[4 * k] = float4(c.w0, c.share);
  g_cut[4 * k + 1] = float4(c.e1, asfloat(c.side | (c.strips ? 0x100u : 0u)));
  g_cut[4 * k + 2] = float4(c.e2, 0);
  g_cut[4 * k + 3] = float4(c.n, 0);
}

Cut LoadCut(uint k) {
  const float4 a = g_cut[4 * k], b = g_cut[4 * k + 1];
  Cut c;
  c.w0 = a.xyz;
  c.share = a.w;
  c.e1 = b.xyz;
  c.side = asuint(b.w) & 0xFFu;
  c.strips = (asuint(b.w) & 0x100u) != 0;
  c.e2 = g_cut[4 * k + 2].xyz;
  c.n = g_cut[4 * k + 3].xyz;
  return c;
}

// A lane's run of one cell's sums, added into g_cell when the cell changes and at the end.
struct Run {
  uint cell;
  float4 a, b, c, d;  // kArea.. (16 words: phase 1's 13, or phase 2's 3 in a)
  float radius;
  float3 lo, hi;  // phase 2: its parts' bounds
};

void Flush(inout Run r, bool phase2, Grid g) {
  if (r.cell == 0xFFFFFFFFu) return;
  const uint at = r.cell * kCellWords;
  if (!phase2) {
    const float v[13] = {r.a.x, r.a.y, r.a.z, r.a.w, r.b.x, r.b.y, r.b.z, r.b.w, r.c.x, r.c.y, r.c.z, r.c.w, r.d.x};
    [unroll] for (uint k = 0; k < 13; ++k) {
      const int f = int(round(v[k] * kFixed));
      if (f != 0) InterlockedAdd(g_cell[at + k], f);
    }
  } else {
    [unroll] for (uint k = 0; k < 3; ++k) {
      const int f = int(round(r.a[k] * kFixed));
      if (f != 0) InterlockedAdd(g_cell[at + kToward + k], f);
    }
    InterlockedMax(g_cell[at + kRadius], asint(r.radius));  // (a float >= 0 orders as its bits)
    if (all(r.lo <= r.hi)) Tighten(g, r.cell, r.lo, r.hi);
  }
  r.a = 0;
  r.b = 0;
  r.c = 0;
  r.d = 0;
  r.radius = 0;
  r.lo = 1e30;
  r.hi = -1e30;
}

// A part of the cell `cell` (its corners c0-c2): the sphere of every other cell its box meets reaches its corners and
// that cell's box its bounds there, so they hold the part's points in that cell (a cell with no area of its own is no
// piece: its radius and box are unused).
void ReachOthers(Grid g, uint cell, float3 c0, float3 c1, float3 c2) {
  const int3 a = clamp(int3(floor((min(c0, min(c1, c2)) - g.low) / g.size)), 0, int3(g.dims) - 1);
  const int3 b = clamp(int3(floor((max(c0, max(c1, c2)) - g.low) / g.size)), 0, int3(g.dims) - 1);
  for (int z = a.z; z <= b.z; ++z)
    for (int y = a.y; y <= b.y; ++y)
      for (int x = a.x; x <= b.x; ++x) {
        const uint k = uint(x) + g.dims.x * (uint(y) + g.dims.y * uint(z));
        if (k == cell) continue;
        const float3 o = g_centre[k];
        InterlockedMax(g_cell[k * kCellWords + kRadius],
                       asint(max(length(c0 - o), max(length(c1 - o), length(c2 - o)))));
        Tighten(g, k, min(c0, min(c1, c2)), max(c0, max(c1, c2)));
      }
}

// Phase 1 (`phase2` false: each cell's area, centre, vector area and normals' second moment) or 2 (what each cell's
// front faces show along its axis, against it and across it; its farthest corner; the spheres of the cells a part's
// box meets) over the instance's triangles' parts (Cut). The group takes its triangles FF7RT_GLOW_PIECE_LANES at a
// time, each lane cutting one into g_cut, and shares their parts out: each lane a run of them in their order (in
// strips across a triangle's longest side, so a lane's parts mostly stay in one cell: Run), the triangles' counts
// summed in g_scan first. (A lane a triangle kept 48 lanes of a long thin prop busy and the rest idle, its triangles
// cut 256 parts each: GlowPieces 0.23 ms on capture 8760, session 110.)
void AddParts(uint4 found, float4 r0, float4 r1, float4 r2, Grid g, float inv_area, float3 inv_extent, uint lane,
              bool phase2) {
  Run run;
  run.cell = 0xFFFFFFFFu;
  run.a = 0;
  run.b = 0;
  run.c = 0;
  run.d = 0;
  run.radius = 0;
  run.lo = 1e30;
  run.hi = -1e30;
  float3 axis = 0, o = 0;  // phase 2: the run's cell's axis and centre
  for (uint first = 0; first < found.w; first += FF7RT_GLOW_PIECE_LANES) {
    Cut c = (Cut)0;
    uint parts = 0;
    if (first + lane < found.w && CutOf(found.z + first + lane, r0, r1, r2, g, inv_area, c)) parts = CutParts(c);
    StoreCut(lane, c);
    g_scan[lane] = parts;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 1; s < FF7RT_GLOW_PIECE_LANES; s <<= 1) {
      const uint before = lane >= s ? g_scan[lane - s] : 0u;
      GroupMemoryBarrierWithGroupSync();
      g_scan[lane] += before;
      GroupMemoryBarrierWithGroupSync();
    }
    // g_scan[k]: the parts of the chunk's triangles to its k-th, inclusive; this lane's share of them.
    const uint total = g_scan[FF7RT_GLOW_PIECE_LANES - 1];
    const uint from = lane * total / FF7RT_GLOW_PIECE_LANES, to = (lane + 1) * total / FF7RT_GLOW_PIECE_LANES;
    uint k = 0, start = 0, end = 0;  // the chunk's triangle in hand (none yet): its parts from `start` to `end`
    for (uint q = from; q < to; ++q) {
      if (q >= end) {
        // The triangle that holds part q: the first from k on whose sum passes it.
        uint lo = k, hi = FF7RT_GLOW_PIECE_LANES - 1;
        while (lo < hi) {
          const uint mid = (lo + hi) >> 1;
          if (g_scan[mid] > q)
            hi = mid;
          else
            lo = mid + 1;
        }
        k = lo;
        start = k > 0 ? g_scan[k - 1] : 0u;
        end = g_scan[k];
        c = LoadCut(k);
      }
      float3 c0, c1, c2;
      float part;
      CutPart(c, q - start, c0, c1, c2, part);
      const float3 centre = (c0 + c1 + c2) / 3;
      const uint cell = CellOf(g, centre);
      if (cell != run.cell) {
        Flush(run, phase2, g);
        run.cell = cell;
        if (phase2) {
          axis = g_axis[cell];
          o = g_centre[cell];
        }
      }
      const float3 n = c.n;
      if (!phase2) {
        const float4 moment = float4(n * n, n.x * n.y);
        run.a += part * float4(1, (centre - g.low) * inv_extent);
        run.b += part * float4(n, moment.x);
        run.c += part * float4(moment.yzw, n.x * n.z);
        run.d.x += part * (n.y * n.z);
      } else {
        const float along = dot(n, axis);
        run.a.xyz += part * float3(max(along, 0.0), max(-along, 0.0), sqrt(saturate(1 - along * along)) / kPi);
        run.radius = max(run.radius, max(length(c0 - o), max(length(c1 - o), length(c2 - o))));
        run.lo = min(run.lo, min(c0, min(c1, c2)));
        run.hi = max(run.hi, max(c0, max(c1, c2)));
        if (g.cut) ReachOthers(g, cell, c0, c1, c2);
      }
    }
    GroupMemoryBarrierWithGroupSync();  // (the chunk's sums and cuts read before the next one's are written)
  }
  Flush(run, phase2, g);
}

[numthreads(FF7RT_GLOW_PIECE_LANES, 1, 1)] void GlowPieces(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint count = min(Work.Load(0), max_found);
  if (group.x >= count) return;  // (the same for the whole group)
  const uint4 found = Work.Load4(FF7RT_GLOW_FOUND_AT + group.x * 16);
  const uint at = (environment + found.x) * 64;
  const float4 r0 = asfloat(Instances.Load4(at)), r1 = asfloat(Instances.Load4(at + 16)),
               r2 = asfloat(Instances.Load4(at + 32));
  // Its box and its area.
  float3 low = 1e30, high = -1e30;
  float area = 0;
  for (uint t = lane; t < found.w; t += FF7RT_GLOW_PIECE_LANES) {
    float3 w0, w1, w2;
    if (!Corners(found.z + t, r0, r1, r2, w0, w1, w2)) continue;
    low = min(low, min(w0, min(w1, w2)));
    high = max(high, max(w0, max(w1, w2)));
    area += 0.5 * length(cross(w1 - w0, w2 - w0));
  }
  low = GroupMin(float4(low, 0), lane).xyz;
  high = -GroupMin(float4(-high, 0), lane).xyz;
  area = GroupSum(float4(area, 0, 0, 0), lane).x;
  if (!all(low <= high) || !(area > 0)) return;  // (uniform)
  // Its grid: one cell within split_radius, else cells of piece_size cm or more, grown until FF7RT_GLOW_CELLS hold it.
  Grid g;
  g.low = low;
  g.extent = high - low;
  g.cut = 0.5 * length(g.extent) > split_radius;
  g.size = g.cut ? piece_size : max(g.extent.x, max(g.extent.y, g.extent.z)) + 1;
  g.dims = 1;
  for (uint k = 0; k < 64 && g.cut; ++k) {
    g.dims = max(uint3(1, 1, 1), uint3(ceil(g.extent / g.size)));
    if (g.dims.x * g.dims.y * g.dims.z <= FF7RT_GLOW_CELLS) break;
    g.size *= 1.25;
  }
  const uint cells = g.dims.x * g.dims.y * g.dims.z;
  if (cells > FF7RT_GLOW_CELLS) return;  // (uniform; never, by the loop's end)
  for (uint w = lane; w < FF7RT_GLOW_CELLS * kCellWords; w += FF7RT_GLOW_PIECE_LANES) g_cell[w] = 0;
  for (uint v = lane; v < FF7RT_GLOW_CELLS * 6; v += FF7RT_GLOW_PIECE_LANES) g_tight[v] = v % 6 < 3 ? 0xFFFFu : 0u;
  if (lane < FF7RT_GLOW_CELLS) {
    g_axis[lane] = float3(0, 0, 1);
    g_centre[lane] = 0;
  }
  GroupMemoryBarrierWithGroupSync();
  const float inv_area = 1.0 / area;
  const float3 inv_extent = 1.0 / max(g.extent, 1e-3);
  // Phase 1: each cell's area, centre, vector area and normals' second moment.
  AddParts(found, r0, r1, r2, g, inv_area, inv_extent, lane, false);
  GroupMemoryBarrierWithGroupSync();
  // Each cell's centre and axis.
  if (lane < cells) {
    const uint c = lane * kCellWords;
    const float a = g_cell[c + kArea];
    if (a > 0) {
      g_centre[lane] =
          g.low + g.extent * float3(g_cell[c + kCentre], g_cell[c + kCentre + 1], g_cell[c + kCentre + 2]) / a;
      g_axis[lane] = Axis(float3(g_cell[c + kMoment], g_cell[c + kMoment + 1], g_cell[c + kMoment + 2]) / a,
                          float3(g_cell[c + kMoment + 3], g_cell[c + kMoment + 4], g_cell[c + kMoment + 5]) / a);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  // Phase 2: what each cell's front faces show along its axis, against it and across it; its farthest corner.
  AddParts(found, r0, r1, r2, g, inv_area, inv_extent, lane, true);
  GroupMemoryBarrierWithGroupSync();
  // The pieces.
  if (lane >= cells) return;
  const uint c = lane * kCellWords;
  const float share = g_cell[c + kArea] / kFixed;
  if (!(share >= min_share)) return;
  uint index;
  Work.InterlockedAdd(8, 1, index);
  if (index >= max_pieces) return;
  const uint slot = found.y & 0x7FFFFFFFu;
  const float4 glow = asfloat(SectionAlbedo.Load4(slot * kSectionBytes + kSectionGlowAt));
  // A two-sided (cut-out) piece shows from behind a face what it shows from in front: from either way along its
  // axis the more of the two (a closed shape's front faces hide its backs, so the two are the same there).
  float toward = g_cell[c + kToward] / kFixed * area, against = g_cell[c + kAgainst] / kFixed * area;
  if ((found.y >> 31) != 0) toward = against = max(toward, against);
  const uint piece = FF7RT_GLOW_OUT_AT + index * FF7RT_GLOW_PIECE_BYTES;
  const float3 world = g_centre[lane] - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  Work.Store4(piece, asuint(float4(world, asfloat(g_cell[c + kRadius]))));
  Work.Store4(piece + 16, asuint(float4(glow.rgb, share * area)));
  Work.Store4(piece + 32, asuint(float4(g_axis[lane], toward)));
  Work.Store4(piece + 48, uint4(asuint(against), asuint(g_cell[c + kAcross] / kFixed * area), (slot << 6) | lane,
                                group.x));
  Work.Store4(piece + 64, uint4(asuint(1.0), asuint(1.0), asuint(1.0), 0));
  // Its box: the bounds of the surface in its cell (Tighten), out by 0.05 cm and four of a world coordinate's float
  // steps (kept in world, met in translated world: glow_lights.hlsli), within its cell (CellOf's), whose sides on the
  // instance's outer sides stand FF7RT_GLOW_BOX_MARGIN out.
  const uint3 at3 = uint3(lane % g.dims.x, (lane / g.dims.x) % g.dims.y, lane / (g.dims.x * g.dims.y));
  const float3 cell_low = g.low + float3(at3) * g.size - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;  // (world)
  const float step = g.size / 65535;
  const uint t = lane * 6;
  const float3 tight_low = cell_low + float3(g_tight[t], g_tight[t + 1], g_tight[t + 2]) * step;
  const float3 tight_high = cell_low + float3(g_tight[t + 3], g_tight[t + 4], g_tight[t + 5]) * step;
  const float3 margin = 0.05 + 4.8e-7 * max(abs(tight_low), abs(tight_high));
  const float3 outer_low = FF7RT_GLOW_BOX_MARGIN * float3(at3 == 0);
  const float3 outer_high = FF7RT_GLOW_BOX_MARGIN * float3(at3 + 1 == g.dims);
  const float3 box_low = max(tight_low - margin, cell_low - outer_low);
  const float3 box_high = min(tight_high + margin, cell_low + g.size + outer_high);
  Work.Store4(piece + 80, asuint(float4(box_low, 0)));
  Work.Store4(piece + 96, asuint(float4(box_high, 0)));
}
