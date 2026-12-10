// Offline Path Tracing + DLSS-RR quantitative & visual verifier (zero external dependencies).
// Decodes 3840x2160 R11G11B10_FLOAT DLSS-RR frame sequences (Vanilla, Hybrid RT, PathTraced) alongside
// GBufferB (B8G8R8A8_UNORM: B=roughness, G=spec, R=metallic, A=shading model) and characters.bin, measuring:
//   1. Character metallic (Cloud's sword / armor) brightness, log2 contrast spread, and temporal jitter
//   2. Character skin/face brightness and temporal smoothness
//   3. Single-frame firefly spikes (across full 4K 2x2 maxima AND 1080p render pixels)
//   4. 64x64 static-tile temporal pulsing range ((max-min)/mean) and 4-frame block RMS (all + glossy env)
//   5. Whole-view, glossy-env, and rough-env exposure/contrast ratios vs Vanilla and Hybrid
//   6. Exposure-matched ACES+sRGB side-by-side PPM renders (full view, sword/metal crop, face crop, heatmap)
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr int kW = 1920;
constexpr int kH = 1080;
constexpr int kW4 = kW * 2;
constexpr int kH4 = kH * 2;
constexpr size_t kPix = size_t{kW} * kH;

float g_lut11[2048];
float g_lut10[1024];

void InitLuts() {
  for (uint32_t i = 0; i < 2048; ++i) {
    int e = static_cast<int>(i >> 6);
    float m = static_cast<float>(i & 63u) / 64.0f;
    g_lut11[i] = e == 0 ? std::ldexp(m, -14) : std::ldexp(1.0f + m, e - 15);
  }
  for (uint32_t i = 0; i < 1024; ++i) {
    int e = static_cast<int>(i >> 5);
    float m = static_cast<float>(i & 31u) / 32.0f;
    g_lut10[i] = e == 0 ? std::ldexp(m, -14) : std::ldexp(1.0f + m, e - 15);
  }
}

float HalfToFloat(uint16_t h) {
  const uint32_t sign = (uint32_t{h} & 0x8000u) << 16;
  const uint32_t exp = (h >> 10) & 0x1Fu;
  const uint32_t mant = h & 0x3FFu;
  uint32_t bits = 0;
  if (exp == 0) {
    if (mant != 0) {
      float f = std::ldexp(static_cast<float>(mant), -24);
      return (h & 0x8000u) ? -f : f;
    }
    bits = sign;
  } else if (exp == 31) {
    bits = sign | 0x7F800000u | (mant << 13);
  } else {
    bits = sign | ((exp + 112u) << 23) | (mant << 13);
  }
  float out = 0.0f;
  std::memcpy(&out, &bits, 4);
  return out;
}

inline float Lum(float r, float g, float b) {
  return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

struct Frame1080 {
  std::vector<float> rgb;      // kPix * 3 (2x2 mean of 4K, or 1080p half4)
  std::vector<float> lum;      // kPix
  std::vector<float> max_lum;  // kPix (max luminance inside each 2x2 4K block, catches 1-px 4K fireflies)
};

bool LoadR11Frame(const std::string& path, Frame1080* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::vector<uint32_t> raw(size_t{kW4} * kH4);
  f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size() * 4));
  if (!f) return false;
  out->rgb.assign(kPix * 3, 0.0f);
  out->lum.assign(kPix, 0.0f);
  out->max_lum.assign(kPix, 0.0f);
  for (int y = 0; y < kH; ++y) {
    const uint32_t* row0 = raw.data() + static_cast<size_t>(y * 2) * kW4;
    const uint32_t* row1 = row0 + kW4;
    for (int x = 0; x < kW; ++x) {
      float sr = 0, sg = 0, sb = 0, ml = 0;
      const uint32_t v[4] = {row0[x * 2], row0[x * 2 + 1], row1[x * 2], row1[x * 2 + 1]};
      for (int k = 0; k < 4; ++k) {
        const float r = g_lut11[v[k] & 0x7FFu];
        const float g = g_lut11[(v[k] >> 11) & 0x7FFu];
        const float b = g_lut10[(v[k] >> 22) & 0x3FFu];
        sr += r;
        sg += g;
        sb += b;
        const float l = Lum(r, g, b);
        if (l > ml) ml = l;
      }
      const size_t idx = static_cast<size_t>(y) * kW + x;
      out->rgb[idx * 3 + 0] = sr * 0.25f;
      out->rgb[idx * 3 + 1] = sg * 0.25f;
      out->rgb[idx * 3 + 2] = sb * 0.25f;
      out->lum[idx] = Lum(sr * 0.25f, sg * 0.25f, sb * 0.25f);
      out->max_lum[idx] = ml;
    }
  }
  return true;
}

bool LoadHalf4Frame(const std::string& path, Frame1080* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::vector<uint16_t> raw(kPix * 4);
  f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size() * 2));
  if (!f) return false;
  out->rgb.assign(kPix * 3, 0.0f);
  out->lum.assign(kPix, 0.0f);
  out->max_lum.assign(kPix, 0.0f);
  for (size_t i = 0; i < kPix; ++i) {
    const float r = std::max(0.0f, HalfToFloat(raw[i * 4 + 0]));
    const float g = std::max(0.0f, HalfToFloat(raw[i * 4 + 1]));
    const float b = std::max(0.0f, HalfToFloat(raw[i * 4 + 2]));
    out->rgb[i * 3 + 0] = r;
    out->rgb[i * 3 + 1] = g;
    out->rgb[i * 3 + 2] = b;
    const float l = Lum(r, g, b);
    out->lum[i] = l;
    out->max_lum[i] = l;
  }
  return true;
}

bool LoadAnyFrame(const std::string& path, Frame1080* out) {
  if (path.size() >= 4 && path.substr(path.size() - 4) == ".r11") return LoadR11Frame(path, out);
  return LoadHalf4Frame(path, out);
}

std::vector<Frame1080> LoadSequence(const std::string& prefix, int f0, int f1) {
  std::vector<Frame1080> seq;
  if (prefix.size() >= 4 && prefix.substr(prefix.size() - 4) == ".r11") {
    Frame1080 fr;
    if (LoadR11Frame(prefix, &fr)) seq.push_back(std::move(fr));
    return seq;
  }
  for (int f = f0; f <= f1; ++f) {
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s_f%03d.r11", prefix.c_str(), f);
    if (!std::filesystem::exists(buf)) continue;
    Frame1080 fr;
    if (LoadR11Frame(buf, &fr)) seq.push_back(std::move(fr));
  }
  return seq;
}

double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0.0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}

inline uint8_t ToSrgb8(float x) {
  x = std::clamp(x, 0.0f, 1.0f);
  const float s = x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
  return static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0L, 255L));
}

inline void AcesTonemap(float r, float g, float b, float ev, uint8_t out[3]) {
  auto tm = [&](float v) {
    v = std::max(0.0f, v * ev);
    return (v * (2.51f * v + 0.03f)) / (v * (2.43f * v + 0.59f) + 0.14f);
  };
  out[0] = ToSrgb8(tm(r));
  out[1] = ToSrgb8(tm(g));
  out[2] = ToSrgb8(tm(b));
}

void WritePpm(const std::string& path, int w, int h, const std::vector<uint8_t>& rgb) {
  std::ofstream f(path, std::ios::binary);
  std::string hdr = "P6\n" + std::to_string(w) + " " + std::to_string(h) + "\n255\n";
  f.write(hdr.data(), static_cast<std::streamsize>(hdr.size()));
  f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
}

struct SeqStats {
  Frame1080 mean;
  std::vector<float> pix_range;  // (max - min) / max(med, floor)
  int fireflies_3x = 0;
  int fireflies_5x = 0;
  double max_spike_ratio = 0.0;
  int spike_x = 0, spike_y = 0, spike_f = 0;
  double tile_range_med = 0.0, tile_range_p90 = 0.0, tile_range_max = 0.0;
  double glossy_tile_range_med = 0.0, glossy_tile_range_p90 = 0.0, glossy_tile_range_max = 0.0;
  double glossy_block4_rms_p90 = 0.0, glossy_block4_rms_max = 0.0;
  int worst_tile_x = 0, worst_tile_y = 0;
  int worst_glossy_x = 0, worst_glossy_y = 0;
  double metal_jitter_med = 0.0, metal_jitter_p90 = 0.0, metal_jitter_p99 = 0.0;
  double skin_jitter_med = 0.0, skin_jitter_p90 = 0.0;
};

SeqStats AnalyzeSeq(const std::vector<Frame1080>& seq, float scene_med, const std::vector<uint8_t>& gb_b,
                    const std::vector<uint8_t>& chars) {
  SeqStats st;
  const size_t n = seq.size();
  st.mean.rgb.assign(kPix * 3, 0.0f);
  st.mean.lum.assign(kPix, 0.0f);
  st.mean.max_lum.assign(kPix, 0.0f);
  st.pix_range.assign(kPix, 0.0f);
  if (n == 0) return st;

  const float inv_n = 1.0f / static_cast<float>(n);
  for (size_t f = 0; f < n; ++f) {
    for (size_t i = 0; i < kPix * 3; ++i) st.mean.rgb[i] += seq[f].rgb[i] * inv_n;
    for (size_t i = 0; i < kPix; ++i) st.mean.lum[i] += seq[f].lum[i] * inv_n;
  }

  if (n < 2) return st;

  // Per-pixel temporal median, firefly spikes, and character jitter.
  const float lum_floor = std::max(scene_med * 0.25f, 1e-4f);
  const float ff_abs = std::max(scene_med * 2.0f, 0.05f);
  std::vector<float> tmp(n);
  std::vector<double> metal_jit, skin_jit;
  for (size_t i = 0; i < kPix; ++i) {
    float mn = 1e30f, mx = 0.0f, mx4 = 0.0f;
    int mx_f = 0;
    for (size_t f = 0; f < n; ++f) {
      const float l = seq[f].lum[i];
      tmp[f] = l;
      if (l < mn) mn = l;
      if (l > mx) mx = l;
      if (seq[f].max_lum[i] > mx4) {
        mx4 = seq[f].max_lum[i];
        mx_f = static_cast<int>(f);
      }
    }
    std::nth_element(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(n / 2), tmp.end());
    const float med = tmp[n / 2];
    const float denom = std::max(med, lum_floor);
    st.pix_range[i] = (mx - mn) / denom;
    // Firefly test using max 4K subpixel excess over temporal median.
    const float spike = mx4 / denom;
    const float jump = mx4 - med;
    if (jump > ff_abs && spike > 3.0f) ++st.fireflies_3x;
    if (jump > ff_abs && spike > 5.0f) ++st.fireflies_5x;
    if (jump > ff_abs && spike > st.max_spike_ratio) {
      st.max_spike_ratio = spike;
      st.spike_x = static_cast<int>(i % kW);
      st.spike_y = static_cast<int>(i / kW);
      st.spike_f = mx_f;
    }

    if (!gb_b.empty() && !chars.empty() && chars[i] != 0) {
      const uint8_t r_metal = gb_b[i * 4 + 2];
      const uint8_t model = gb_b[i * 4 + 3] & 15u;
      const bool is_skin = (model == 5 || model == 6);
      const bool is_metal = (!is_skin && model != 7 && model != 0 && r_metal >= 128);
      if ((is_metal || is_skin) && med > scene_med * 0.05f) {
        double sq = 0.0;
        for (size_t f = 1; f < n; ++f) {
          const double d = (seq[f].lum[i] - seq[f - 1].lum[i]) / denom;
          sq += d * d;
        }
        const double rms = std::sqrt(sq / static_cast<double>(n - 1));
        if (is_metal) metal_jit.push_back(rms);
        if (is_skin) skin_jit.push_back(rms);
      }
    }
  }
  st.metal_jitter_med = Percentile(metal_jit, 0.50);
  st.metal_jitter_p90 = Percentile(metal_jit, 0.90);
  st.metal_jitter_p99 = Percentile(metal_jit, 0.99);
  st.skin_jitter_med = Percentile(skin_jit, 0.50);
  st.skin_jitter_p90 = Percentile(skin_jit, 0.90);

  // 64x64 tile macro temporal pulsing (range & 4-frame block RMS).
  const int tx_n = kW / 64, ty_n = kH / 64;
  std::vector<double> all_ranges, glossy_ranges, glossy_b4;
  for (int ty = 0; ty < ty_n; ++ty) {
    for (int tx = 0; tx < tx_n; ++tx) {
      int glossy_cnt = 0;
      std::vector<double> tile_f(n, 0.0);
      for (int dy = 0; dy < 64; ++dy) {
        const int y = ty * 64 + dy;
        for (int dx = 0; dx < 64; ++dx) {
          const int x = tx * 64 + dx;
          const size_t idx = static_cast<size_t>(y) * kW + x;
          if (!gb_b.empty() && !chars.empty() && chars[idx] == 0) {
            const float rough = gb_b[idx * 4 + 0] / 255.0f;
            const float metal = gb_b[idx * 4 + 2] / 255.0f;
            const uint8_t model = gb_b[idx * 4 + 3] & 15u;
            if (model != 0 && model != 7 && (rough < 0.45f || metal >= 0.10f)) ++glossy_cnt;
          }
          for (size_t f = 0; f < n; ++f) tile_f[f] += seq[f].lum[idx];
        }
      }
      double avg = 0.0, mn = 1e30, mx = 0.0;
      for (size_t f = 0; f < n; ++f) {
        tile_f[f] /= 4096.0;
        avg += tile_f[f];
        if (tile_f[f] < mn) mn = tile_f[f];
        if (tile_f[f] > mx) mx = tile_f[f];
      }
      avg /= static_cast<double>(n);
      if (avg < scene_med * 0.05) continue;
      const double rng = (mx - mn) / avg;
      all_ranges.push_back(rng);
      if (rng > st.tile_range_max) {
        st.tile_range_max = rng;
        st.worst_tile_x = tx * 64;
        st.worst_tile_y = ty * 64;
      }
      if (glossy_cnt >= 512) {
        glossy_ranges.push_back(rng);
        if (rng > st.glossy_tile_range_max) {
          st.glossy_tile_range_max = rng;
          st.worst_glossy_x = tx * 64;
          st.worst_glossy_y = ty * 64;
        }
        if (n >= 8) {
          const size_t nb = n / 4;
          double sq = 0.0;
          for (size_t b = 0; b < nb; ++b) {
            double ba = 0.0;
            for (size_t k = 0; k < 4; ++k) ba += tile_f[b * 4 + k] * 0.25;
            const double d = (ba - avg) / avg;
            sq += d * d;
          }
          const double b4 = std::sqrt(sq / static_cast<double>(nb));
          glossy_b4.push_back(b4);
          if (b4 > st.glossy_block4_rms_max) st.glossy_block4_rms_max = b4;
        }
      }
    }
  }
  st.tile_range_med = Percentile(all_ranges, 0.50);
  st.tile_range_p90 = Percentile(all_ranges, 0.90);
  st.glossy_tile_range_med = Percentile(glossy_ranges, 0.50);
  st.glossy_tile_range_p90 = Percentile(glossy_ranges, 0.90);
  st.glossy_block4_rms_p90 = Percentile(glossy_b4, 0.90);
  return st;
}

struct MaskReport {
  size_t count = 0;
  double pt_over_van_med = 0, pt_over_van_sum = 0;
  double pt_over_hyb_med = 0, pt_over_hyb_sum = 0;
  double van_spread = 0, hyb_spread = 0, pt_spread = 0;
  int min_x = kW, min_y = kH, max_x = 0, max_y = 0;
};

template <typename Pred>
MaskReport CompareMask(const Frame1080& van, const Frame1080& hyb, const Frame1080& pt, float floor_lum, Pred pred) {
  MaskReport r;
  std::vector<double> rv, rh, lv, lh, lp;
  double sv = 0, sh = 0, sp = 0;
  for (int y = 0; y < kH; ++y) {
    for (int x = 0; x < kW; ++x) {
      const size_t i = static_cast<size_t>(y) * kW + x;
      if (!pred(i)) continue;
      if (x < r.min_x) r.min_x = x;
      if (y < r.min_y) r.min_y = y;
      if (x > r.max_x) r.max_x = x;
      if (y > r.max_y) r.max_y = y;
      const float v = van.lum[i], h = hyb.lum[i], p = pt.lum[i];
      if (v <= floor_lum && h <= floor_lum && p <= floor_lum) continue;
      ++r.count;
      sv += v;
      sh += h;
      sp += p;
      if (v > floor_lum) rv.push_back(p / v);
      if (h > floor_lum) rh.push_back(p / h);
      lv.push_back(std::log2(std::max(v, 1e-6f)));
      lh.push_back(std::log2(std::max(h, 1e-6f)));
      lp.push_back(std::log2(std::max(p, 1e-6f)));
    }
  }
  r.pt_over_van_med = Percentile(rv, 0.50);
  r.pt_over_van_sum = sv > 0 ? sp / sv : 0;
  r.pt_over_hyb_med = Percentile(rh, 0.50);
  r.pt_over_hyb_sum = sh > 0 ? sp / sh : 0;
  r.van_spread = Percentile(lv, 0.90) - Percentile(lv, 0.10);
  r.hyb_spread = Percentile(lh, 0.90) - Percentile(lh, 0.10);
  r.pt_spread = Percentile(lp, 0.90) - Percentile(lp, 0.10);
  return r;
}

void WriteSideBySideCrop(const std::string& path, const Frame1080& a, const Frame1080& b, const Frame1080& c, int x0,
                         int y0, int cw, int ch, float ev) {
  x0 = std::clamp(x0, 0, kW - cw);
  y0 = std::clamp(y0, 0, kH - ch);
  const int gap = 4;
  const int W = cw * 3 + gap * 2;
  std::vector<uint8_t> out(static_cast<size_t>(W) * ch * 3, 255);
  const Frame1080* fs[3] = {&a, &b, &c};
  for (int p = 0; p < 3; ++p) {
    const int ox = p * (cw + gap);
    for (int y = 0; y < ch; ++y) {
      for (int x = 0; x < cw; ++x) {
        const size_t si = static_cast<size_t>(y0 + y) * kW + (x0 + x);
        uint8_t rgb[3];
        AcesTonemap(fs[p]->rgb[si * 3], fs[p]->rgb[si * 3 + 1], fs[p]->rgb[si * 3 + 2], ev, rgb);
        const size_t di = (static_cast<size_t>(y) * W + (ox + x)) * 3;
        out[di + 0] = rgb[0];
        out[di + 1] = rgb[1];
        out[di + 2] = rgb[2];
      }
    }
  }
  WritePpm(path, W, ch, out);
}

void WriteHalfComparison(const std::string& path, const Frame1080& a, const Frame1080& b, const Frame1080& c,
                         float ev) {
  const int hw = kW / 2, hh = kH / 2, gap = 4;
  const int W = hw * 3 + gap * 2;
  std::vector<uint8_t> out(static_cast<size_t>(W) * hh * 3, 255);
  const Frame1080* fs[3] = {&a, &b, &c};
  for (int p = 0; p < 3; ++p) {
    const int ox = p * (hw + gap);
    for (int y = 0; y < hh; ++y) {
      for (int x = 0; x < hw; ++x) {
        float sr = 0, sg = 0, sb = 0;
        for (int dy = 0; dy < 2; ++dy)
          for (int dx = 0; dx < 2; ++dx) {
            const size_t si = static_cast<size_t>(y * 2 + dy) * kW + (x * 2 + dx);
            sr += fs[p]->rgb[si * 3 + 0];
            sg += fs[p]->rgb[si * 3 + 1];
            sb += fs[p]->rgb[si * 3 + 2];
          }
        uint8_t rgb[3];
        AcesTonemap(sr * 0.25f, sg * 0.25f, sb * 0.25f, ev, rgb);
        const size_t di = (static_cast<size_t>(y) * W + (ox + x)) * 3;
        out[di + 0] = rgb[0];
        out[di + 1] = rgb[1];
        out[di + 2] = rgb[2];
      }
    }
  }
  WritePpm(path, W, hh, out);
}

void WriteHeatmapComparison(const std::string& path, const std::vector<float>& hyb_rng,
                            const std::vector<float>& pt_rng) {
  const int hw = kW / 2, hh = kH / 2, gap = 4;
  const int W = hw * 2 + gap;
  std::vector<uint8_t> out(static_cast<size_t>(W) * hh * 3, 255);
  const std::vector<float>* maps[2] = {&hyb_rng, &pt_rng};
  for (int p = 0; p < 2; ++p) {
    const int ox = p * (hw + gap);
    for (int y = 0; y < hh; ++y) {
      for (int x = 0; x < hw; ++x) {
        float m = 0;
        for (int dy = 0; dy < 2; ++dy)
          for (int dx = 0; dx < 2; ++dx)
            m = std::max(m, (*maps[p])[static_cast<size_t>(y * 2 + dy) * kW + (x * 2 + dx)]);
        // 0% -> black, 15% -> bright red, 30%+ -> yellow/white
        const float v = std::clamp(m * 4.0f, 0.0f, 1.0f);
        const uint8_t r = static_cast<uint8_t>(std::clamp(v * 2.0f, 0.0f, 1.0f) * 255.0f);
        const uint8_t g = static_cast<uint8_t>(std::clamp((v - 0.5f) * 2.0f, 0.0f, 1.0f) * 255.0f);
        const uint8_t b = static_cast<uint8_t>(std::clamp((v - 0.85f) * 6.6f, 0.0f, 1.0f) * 255.0f);
        const size_t di = (static_cast<size_t>(y) * W + (ox + x)) * 3;
        out[di + 0] = r;
        out[di + 1] = g;
        out[di + 2] = b;
      }
    }
  }
  WritePpm(path, W, hh, out);
}

}  // namespace

int main(int argc, char** argv) {
  InitLuts();
  std::string vanilla_path, hybrid_prefix, pt_prefix, gbuffer_b_path, chars_path, out_prefix, label = "scene";
  int f0 = 16, f1 = 32;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--label" && i + 1 < argc) label = argv[++i];
    else if (a == "--vanilla" && i + 1 < argc) vanilla_path = argv[++i];
    else if (a == "--hybrid" && i + 1 < argc) hybrid_prefix = argv[++i];
    else if (a == "--pt" && i + 1 < argc) pt_prefix = argv[++i];
    else if (a == "--gbuffer-b" && i + 1 < argc) gbuffer_b_path = argv[++i];
    else if (a == "--characters" && i + 1 < argc) chars_path = argv[++i];
    else if (a == "--out-prefix" && i + 1 < argc) out_prefix = argv[++i];
    else if (a == "--frames" && i + 1 < argc) {
      const std::string s = argv[++i];
      const size_t c = s.find(',');
      if (c != std::string::npos) {
        f0 = std::atoi(s.substr(0, c).c_str());
        f1 = std::atoi(s.substr(c + 1).c_str());
      }
    }
  }
  if (vanilla_path.empty() || hybrid_prefix.empty() || pt_prefix.empty()) {
    std::printf(
        "usage: rr_verify --vanilla <file> --hybrid <prefix|.r11> --pt <prefix|.r11> "
        "[--gbuffer-b <bin>] [--characters <bin>] [--frames 16,32] [--out-prefix <pfx>] [--label <name>]\n");
    return 2;
  }

  Frame1080 van;
  if (!LoadAnyFrame(vanilla_path, &van)) {
    std::printf("failed to load vanilla: %s\n", vanilla_path.c_str());
    return 2;
  }
  const auto hyb_seq = LoadSequence(hybrid_prefix, f0, f1);
  const auto pt_seq = LoadSequence(pt_prefix, f0, f1);
  if (hyb_seq.empty() || pt_seq.empty()) {
    std::printf("empty sequence: hybrid=%zu pt=%zu\n", hyb_seq.size(), pt_seq.size());
    return 2;
  }

  std::vector<uint8_t> gb_b, chars;
  if (!gbuffer_b_path.empty()) {
    std::ifstream f(gbuffer_b_path, std::ios::binary);
    gb_b.resize(kPix * 4);
    f.read(reinterpret_cast<char*>(gb_b.data()), static_cast<std::streamsize>(gb_b.size()));
    if (!f) gb_b.clear();
  }
  if (!chars_path.empty()) {
    std::ifstream f(chars_path, std::ios::binary);
    chars.resize(kPix);
    f.read(reinterpret_cast<char*>(chars.data()), static_cast<std::streamsize>(chars.size()));
    if (!f) chars.clear();
  }

  // Scene median luminance from Vanilla (non-zero lit pixels).
  std::vector<double> vlums;
  vlums.reserve(kPix);
  for (size_t i = 0; i < kPix; ++i)
    if (van.lum[i] > 1e-6f) vlums.push_back(van.lum[i]);
  const float scene_med = static_cast<float>(Percentile(vlums, 0.50));
  const float lit_floor = scene_med / 64.0f;

  const SeqStats hs = AnalyzeSeq(hyb_seq, scene_med, gb_b, chars);
  const SeqStats ps = AnalyzeSeq(pt_seq, scene_med, gb_b, chars);

  std::printf("==================== %s (Hybrid %zu fr, PT %zu fr, scene_med=%.4f) ====================\n",
              label.c_str(), hyb_seq.size(), pt_seq.size(), scene_med);

  const auto view_rep = CompareMask(van, hs.mean, ps.mean, lit_floor, [&](size_t) { return true; });
  std::printf("WHOLE VIEW   (%7zu px): PT/Van med=%.3fx sum=%.3fx | PT/Hyb med=%.3fx sum=%.3fx\n", view_rep.count,
              view_rep.pt_over_van_med, view_rep.pt_over_van_sum, view_rep.pt_over_hyb_med, view_rep.pt_over_hyb_sum);

  // 64x64 tile brightness distribution
  std::vector<double> t_pv, t_ph;
  for (int ty = 0; ty < kH / 64; ++ty) {
    for (int tx = 0; tx < kW / 64; ++tx) {
      double sv = 0, sh = 0, sp = 0;
      for (int dy = 0; dy < 64; ++dy)
        for (int dx = 0; dx < 64; ++dx) {
          const size_t i = static_cast<size_t>(ty * 64 + dy) * kW + (tx * 64 + dx);
          sv += van.lum[i];
          sh += hs.mean.lum[i];
          sp += ps.mean.lum[i];
        }
      if (sv > 4096.0 * lit_floor) t_pv.push_back(sp / sv);
      if (sh > 4096.0 * lit_floor) t_ph.push_back(sp / sh);
    }
  }
  std::printf("64px TILES   (%7zu   ): PT/Van p10=%.3f med=%.3f p90=%.3f | PT/Hyb p10=%.3f med=%.3f p90=%.3f\n",
              t_ph.size(), Percentile(t_pv, 0.10), Percentile(t_pv, 0.50), Percentile(t_pv, 0.90),
              Percentile(t_ph, 0.10), Percentile(t_ph, 0.50), Percentile(t_ph, 0.90));

  MaskReport metal_rep, skin_rep;
  if (!gb_b.empty() && !chars.empty()) {
    metal_rep = CompareMask(van, hs.mean, ps.mean, lit_floor * 0.25f, [&](size_t i) {
      const uint8_t m = gb_b[i * 4 + 3] & 15u;
      return chars[i] != 0 && m != 0 && m != 5 && m != 6 && m != 7 && gb_b[i * 4 + 2] >= 128;
    });
    skin_rep = CompareMask(van, hs.mean, ps.mean, lit_floor * 0.25f, [&](size_t i) {
      const uint8_t m = gb_b[i * 4 + 3] & 15u;
      return chars[i] != 0 && (m == 5 || m == 6);
    });
    // The characters and props that are neither metal nor skin (cloth, leather, wood): the level of their diffuse
    // light, the characters' floor in it.
    const auto other_rep = CompareMask(van, hs.mean, ps.mean, lit_floor * 0.25f, [&](size_t i) {
      const uint8_t m = gb_b[i * 4 + 3] & 15u;
      return chars[i] != 0 && m != 0 && m != 5 && m != 6 && m != 7 && gb_b[i * 4 + 2] < 128;
    });
    const auto glossy_rep = CompareMask(van, hs.mean, ps.mean, lit_floor, [&](size_t i) {
      const uint8_t m = gb_b[i * 4 + 3] & 15u;
      return chars[i] == 0 && m != 0 && m != 7 && (gb_b[i * 4 + 0] < 115 || gb_b[i * 4 + 2] >= 26);
    });
    const auto rough_rep = CompareMask(van, hs.mean, ps.mean, lit_floor, [&](size_t i) {
      const uint8_t m = gb_b[i * 4 + 3] & 15u;
      return chars[i] == 0 && m != 0 && m != 7 && gb_b[i * 4 + 0] >= 115 && gb_b[i * 4 + 2] < 26;
    });
    std::printf(
        "CHAR METAL   (%7zu px): PT/Van med=%.3fx sum=%.3fx | PT/Hyb med=%.3fx sum=%.3fx | contrast(log2) Van=%.2f "
        "Hyb=%.2f PT=%.2f\n",
        metal_rep.count, metal_rep.pt_over_van_med, metal_rep.pt_over_van_sum, metal_rep.pt_over_hyb_med,
        metal_rep.pt_over_hyb_sum, metal_rep.van_spread, metal_rep.hyb_spread, metal_rep.pt_spread);
    std::printf("CHAR SKIN    (%7zu px): PT/Van med=%.3fx sum=%.3fx | PT/Hyb med=%.3fx sum=%.3fx\n", skin_rep.count,
                skin_rep.pt_over_van_med, skin_rep.pt_over_van_sum, skin_rep.pt_over_hyb_med, skin_rep.pt_over_hyb_sum);
    std::printf("CHAR OTHER   (%7zu px): PT/Van med=%.3fx sum=%.3fx | PT/Hyb med=%.3fx sum=%.3fx\n", other_rep.count,
                other_rep.pt_over_van_med, other_rep.pt_over_van_sum, other_rep.pt_over_hyb_med,
                other_rep.pt_over_hyb_sum);
    std::printf("ENV GLOSSY   (%7zu px): PT/Van med=%.3fx sum=%.3fx | PT/Hyb med=%.3fx sum=%.3fx\n", glossy_rep.count,
                glossy_rep.pt_over_van_med, glossy_rep.pt_over_van_sum, glossy_rep.pt_over_hyb_med,
                glossy_rep.pt_over_hyb_sum);
    std::printf("ENV ROUGH    (%7zu px): PT/Van med=%.3fx sum=%.3fx | PT/Hyb med=%.3fx sum=%.3fx\n", rough_rep.count,
                rough_rep.pt_over_van_med, rough_rep.pt_over_van_sum, rough_rep.pt_over_hyb_med,
                rough_rep.pt_over_hyb_sum);
  }

  std::printf(
      "FIREFLIES    (4K max/med): Hyb >3x=%d >5x=%d (max=%.2fx @ %d,%d) | PT >3x=%d >5x=%d (max=%.2fx @ %d,%d f+%d)\n",
      hs.fireflies_3x, hs.fireflies_5x, hs.max_spike_ratio, hs.spike_x, hs.spike_y, ps.fireflies_3x, ps.fireflies_5x,
      ps.max_spike_ratio, ps.spike_x, ps.spike_y, ps.spike_f);
  std::printf(
      "PULSING ALL  (64px range): Hyb med=%.2f%% p90=%.2f%% max=%.2f%% @(%d,%d) | PT med=%.2f%% p90=%.2f%% max=%.2f%% "
      "@(%d,%d)\n",
      hs.tile_range_med * 100, hs.tile_range_p90 * 100, hs.tile_range_max * 100, hs.worst_tile_x, hs.worst_tile_y,
      ps.tile_range_med * 100, ps.tile_range_p90 * 100, ps.tile_range_max * 100, ps.worst_tile_x, ps.worst_tile_y);
  std::printf(
      "PULSING GLOS (64px range): Hyb med=%.2f%% p90=%.2f%% max=%.2f%% (b4 p90=%.2f%%) | PT med=%.2f%% p90=%.2f%% "
      "max=%.2f%% @(%d,%d) (b4 p90=%.2f%% max=%.2f%%)\n",
      hs.glossy_tile_range_med * 100, hs.glossy_tile_range_p90 * 100, hs.glossy_tile_range_max * 100,
      hs.glossy_block4_rms_p90 * 100, ps.glossy_tile_range_med * 100, ps.glossy_tile_range_p90 * 100,
      ps.glossy_tile_range_max * 100, ps.worst_glossy_x, ps.worst_glossy_y, ps.glossy_block4_rms_p90 * 100,
      ps.glossy_block4_rms_max * 100);
  std::printf(
      "CHAR JITTER  (frame RMS ): Hyb metal med=%.2f%% p90=%.2f%% p99=%.2f%% skin p90=%.2f%% | PT metal med=%.2f%% "
      "p90=%.2f%% p99=%.2f%% skin p90=%.2f%%\n",
      hs.metal_jitter_med * 100, hs.metal_jitter_p90 * 100, hs.metal_jitter_p99 * 100, hs.skin_jitter_p90 * 100,
      ps.metal_jitter_med * 100, ps.metal_jitter_p90 * 100, ps.metal_jitter_p99 * 100, ps.skin_jitter_p90 * 100);

  if (!out_prefix.empty()) {
    const float ev = 0.22f / std::max(scene_med, 1e-4f);
    WriteHalfComparison(out_prefix + "_full.ppm", van, hs.mean, ps.mean, ev);
    if (hyb_seq.size() >= 2 && pt_seq.size() >= 2)
      WriteHeatmapComparison(out_prefix + "_heatmap.ppm", hs.pix_range, ps.pix_range);
    if (metal_rep.count > 50) {
      const int cx = (metal_rep.min_x + metal_rep.max_x) / 2;
      const int cy = (metal_rep.min_y + metal_rep.max_y) / 2;
      const int cw = std::clamp(std::max(metal_rep.max_x - metal_rep.min_x + 120, 320), 256, 640);
      const int ch = std::clamp(std::max(metal_rep.max_y - metal_rep.min_y + 120, 320), 256, 640);
      WriteSideBySideCrop(out_prefix + "_metal.ppm", van, hs.mean, ps.mean, cx - cw / 2, cy - ch / 2, cw, ch, ev);
      std::printf("  saved %s_metal.ppm (box %d,%d %dx%d)\n", out_prefix.c_str(), cx - cw / 2, cy - ch / 2, cw, ch);
    }
    if (skin_rep.count > 50) {
      const int cx = (skin_rep.min_x + skin_rep.max_x) / 2;
      const int cy = (skin_rep.min_y + skin_rep.max_y) / 2;
      const int cw = std::clamp(std::max(skin_rep.max_x - skin_rep.min_x + 120, 320), 256, 640);
      const int ch = std::clamp(std::max(skin_rep.max_y - skin_rep.min_y + 120, 320), 256, 640);
      WriteSideBySideCrop(out_prefix + "_skin.ppm", van, hs.mean, ps.mean, cx - cw / 2, cy - ch / 2, cw, ch, ev);
      std::printf("  saved %s_skin.ppm (box %d,%d %dx%d)\n", out_prefix.c_str(), cx - cw / 2, cy - ch / 2, cw, ch);
    }
    if (ps.glossy_tile_range_max > 0) {
      WriteSideBySideCrop(out_prefix + "_worst_glossy.ppm", van, hs.mean, ps.mean, ps.worst_glossy_x - 128,
                          ps.worst_glossy_y - 128, 320, 320, ev);
    }
    std::printf("  saved %s_full.ppm and %s_heatmap.ppm\n", out_prefix.c_str(), out_prefix.c_str());
  }
  return 0;
}
