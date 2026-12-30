// What glows in a picture, as the GPU finds it (src/lamps/lamp_scan.hlsl) and the CPU reads it back
// (src/lamps/lamp_scan.hpp), by our copy of the picture and by the game's own target. On a wall with a person against
// it: a patch that glows is found with its strength toward the camera, its size, its middle and the way it faces, at
// each of the four turns the pixels are gone over in; one on the person, one darker than a lamp and one that holds no
// number are not. A place on the wall is seen, one behind it, one beside the picture and one behind the camera are not,
// and one in the air before it is. Eight scans of it make a lamp of that strength (src/lamps/found_lamps.hpp), and none
// comes twice or before the GPU is done. Asked for its copies the scan names what its glass is of and finds the others
// of that mesh, turned and moved as each is: of a piece of the environment in our scene, of a prop in the game's own
// table of them (src/geometry/scene_places.h). SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "geometry/scene_places.h"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "lamps/found_lamps.hpp"
#include "lamps/lamp_scan.h"
#include "lamps/lamp_scan.hpp"
#include "textures.hpp"

namespace ff7rt::test {

// The scene's instances with others after the environment's first, the wall that the lamp is on: some of them of its
// mesh (the same structure and record), turned and moved. Where the lamp is in each, and the way it faces there: `at`
// its place, translated world.
struct OtherWalls {
  std::vector<D3D12_RAYTRACING_INSTANCE_DESC> descs;
  std::vector<lamp_scan::Copy> copies;
};
inline OtherWalls MakeOtherWalls(uint32_t count, const double at[3], const float camera[3], float within) {
  OtherWalls o;
  D3D12_RAYTRACING_INSTANCE_DESC wall = {};
  wall.Transform[0][0] = wall.Transform[1][1] = wall.Transform[2][2] = 1;
  wall.InstanceID = 7;
  wall.InstanceMask = 0xF3;
  wall.AccelerationStructure = 0x123456789000ull;
  o.descs.push_back(wall);
  for (uint32_t i = 1; i < count; ++i) {
    D3D12_RAYTRACING_INSTANCE_DESC d = wall;
    const double turn = 0.37 * i, tilt = 0.21 * i, c = std::cos(turn), s = std::sin(turn), a = std::cos(tilt),
                 b = std::sin(tilt);
    // (A turn about z after one about x.)
    const double r[3][3] = {{c, -s * a, s * b}, {s, c * a, -c * b}, {0, b, a}};
    const double t[3] = {-40.0 * i, 25.0 * i, 3.0 * i};
    for (int j = 0; j < 3; ++j) {
      for (int k = 0; k < 3; ++k) d.Transform[j][k] = static_cast<float>(r[j][k]);
      d.Transform[j][3] = static_cast<float>(t[j]);
    }
    d.InstanceMask = i % 5 == 0 ? 0x33 : 0xF3;  // (its mask is no matter)
    if (i % 3 == 1) d.AccelerationStructure += 256;
    if (i % 3 == 2 && i % 2 == 0) d.InstanceID = 8;
    if (i % 41 == 0) d = {};
    o.descs.push_back(d);
    if (i % 41 == 0 || i % 3 == 1 || (i % 3 == 2 && i % 2 == 0)) continue;
    lamp_scan::Copy copy;
    double far2 = 0;
    for (int j = 0; j < 3; ++j) {
      const double p = r[j][0] * at[0] + r[j][1] * at[1] + r[j][2] * at[2] + t[j];
      far2 += p * p;
      copy.place[j] = static_cast<float>(camera[j] + p);
      copy.facing[j] = static_cast<float>(-r[j][0]);  // (the wall faces -x)
    }
    if (far2 < double{within} * within) o.copies.push_back(copy);
  }
  return o;
}

// The same wall as a prop, turned, tilted and a little larger than its mesh, and the game's table of its props: that
// one among them, others of its box (its copies), and what is none: one larger or smaller, one whose box is another by
// the last bit, one that stands in the same place once more. In the wall's own place stand two other things too: a
// room, whose box has the lamp in it as well, and something small beside the lamp. `at`: the lamp, from the camera.
struct OtherProps {
  std::vector<D3D12_RAYTRACING_INSTANCE_DESC> descs;
  std::vector<uint32_t> table;
  std::vector<lamp_scan::Copy> copies;
};
inline OtherProps MakeOtherProps(const double at[3], const float camera[3], float within) {
  OtherProps o;
  o.table.resize(FF7RT_PLACES_BYTES / 4);
  o.table[0] = FF7RT_PLACES_MOST;
  struct Placed {
    double axis[3][3], place[3];
  };
  const auto turned = [](double turn, double tilt, double scale) {
    const double c = std::cos(turn), s = std::sin(turn), a = std::cos(tilt), b = std::sin(tilt);
    return Placed{{{scale * c, scale * s, 0},
                   {-scale * s * a, scale * c * a, scale * b},
                   {scale * s * b, -scale * c * b, scale * a}},
                  {}};
  };
  using Box = std::array<float, 6>;
  const auto put = [&](uint32_t id, const Placed& p, const Box& box) {
    float entry[FF7RT_PLACE_BYTES / 4];
    for (int r = 0; r < 3; ++r) {
      for (int k = 0; k < 3; ++k) entry[4 * r + k] = static_cast<float>(p.axis[r][k]);
      entry[4 * r + 3] = static_cast<float>(p.place[r]);
    }
    std::copy(box.begin(), box.end(), entry + 12);
    std::memcpy(o.table.data() + (FF7RT_PLACES_AT + size_t{id} * FF7RT_PLACE_BYTES) / 4, entry, sizeof(entry));
  };
  constexpr double kScale = 1.1, kInMesh[3] = {12, -30, 55};
  const Box own = {-20, -50, 0, 20, 40.3f, 80};
  Box other = own;
  other[4] = std::nextafter(other[4], 100.0f);
  Placed wall = turned(0.7, 0.3, kScale);
  double faces[3] = {};  // (the wall faces -x)
  for (int k = 0; k < 3; ++k) {
    wall.place[k] = camera[k] + at[k];
    for (int r = 0; r < 3; ++r) wall.place[k] -= kInMesh[r] * wall.axis[r][k];
    faces[k] = -wall.axis[k][0] / kScale;
  }
  put(20, wall, {-900, -900, -900, 900, 900, 900});
  put(21, wall, own);
  put(22, wall, {0, 0, 0, 5, 5, 5});
  put(23, wall, own);
  Placed near_it = wall;
  near_it.place[0] += 3;
  put(24, near_it, {0, -40, 40, 20, 0, 60});
  for (uint32_t i = 40; i < 400; ++i) {
    const uint32_t id = i == 41 ? FF7RT_PLACES_MOST - 1 : i;
    Placed p = turned(0.37 * i, 0.21 * i, i % 4 == 2 ? 1.5 : kScale);
    const double from[3] = {-40.0 * (i - 40), 25.0 * (i - 40), 3.0 * i};
    for (int k = 0; k < 3; ++k) p.place[k] = camera[k] + from[k];
    if (i % 4 != 0) put(id, p, i % 4 == 3 ? other : own);
    if (i % 4 != 1) continue;
    lamp_scan::Copy copy;
    double far2 = 0;
    for (int k = 0; k < 3; ++k) {
      double there = from[k], facing = 0;
      for (int r = 0; r < 3; ++r) there += kInMesh[r] * p.axis[r][k], facing += faces[r] * p.axis[r][k] / kScale;
      far2 += there * there;
      copy.place[k] = static_cast<float>(camera[k] + there);
      copy.facing[k] = static_cast<float>(facing);
    }
    if (far2 < double{within} * within) o.copies.push_back(copy);
  }
  D3D12_RAYTRACING_INSTANCE_DESC draw = {};
  for (int j = 0; j < 3; ++j) {
    for (int r = 0; r < 3; ++r) draw.Transform[j][r] = static_cast<float>(wall.axis[r][j]);
    draw.Transform[j][3] = static_cast<float>(wall.place[j] - camera[j]);
  }
  o.descs.push_back(draw);
  return o;
}

// `view`: the View of a camera at the origin that looks along +x, its picture `width` by `height` pixels, `tan_x` and
// `tan_y` wide and high at 1 cm, reversed depth from `near_plane` cm on. `tlas`: a wall across x, `wall` cm ahead, and
// a person whose front is on it from 200 to 300 cm to the side and 50 cm up and down.
inline void CheckLampScan(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, ID3D12Resource* depth,
                          std::vector<float> view, float near_plane, float tan_x, float tan_y,
                          D3D12_GPU_VIRTUAL_ADDRESS tlas, float wall) {
  using Microsoft::WRL::ComPtr;
  // (Far from the world's middle, and across a boundary of the cells' numbers: 51200 cm are 1,024 of them.)
  const float camera[3] = {102150, -61500, -30};
  float* clip = view.data() + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP / 4;
  clip[0 * 4 + 3] = 1;           // w: the way ahead
  clip[1 * 4 + 0] = 1 / tan_x;   // clip x: to the side
  clip[2 * 4 + 1] = 1 / tan_y;   // clip y: up
  clip[3 * 4 + 2] = near_plane;  // z
  for (int k = 0; k < 3; ++k) view[FF7RT_VIEW_PRE_VIEW_TRANSLATION / 4 + k] = -camera[k];
  constexpr float kWhite = 128;  // nits
  const float across = 2 * wall * tan_x / static_cast<float>(width),
              down = 2 * wall * tan_y / static_cast<float>(height);
  const auto point = [&](float px, float py, float out[3]) {
    out[0] = wall;
    out[1] = (2 * (px + 0.5f) / static_cast<float>(width) - 1) * wall * tan_x;
    out[2] = (1 - 2 * (py + 0.5f) / static_cast<float>(height)) * wall * tan_y;
  };
  struct Patch {
    uint32_t x, y, w, h;
    float nits[3];
  };
  const float none = std::numeric_limits<float>::infinity();
  const Patch lamp = {60, 40, 20, 10, {500, 300, 100}};
  const Patch patches[] = {lamp,
                           {186, 66, 12, 12, {500, 300, 100}},  // on the person
                           {100, 100, 20, 10, {60, 60, 60}},    // under half of white
                           {140, 20, 8, 8, {none, 300, 100}}};
  std::vector<uint16_t> pixels(size_t{4} * width * height, FloatToHalf(1 / kWhite));
  for (const Patch& p : patches)
    for (uint32_t y = p.y; y < p.y + p.h; ++y)
      for (uint32_t x = p.x; x < p.x + p.w; ++x)
        for (int k = 0; k < 3; ++k)
          pixels[4 * (size_t{y} * width + x) + k] = std::isfinite(p.nits[k]) ? FloatToHalf(p.nits[k] / kWhite) : 0x7C00;
  // What it shows toward the camera: its light on each pixel's piece of the wall, seen at a slant.
  double cd[3] = {}, at[3] = {}, lum = 0, area = 0;
  for (uint32_t y = lamp.y; y < lamp.y + lamp.h; ++y)
    for (uint32_t x = lamp.x; x < lamp.x + lamp.w; ++x) {
      float p[3];
      point(static_cast<float>(x), static_cast<float>(y), p);
      const double cosine = wall / std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
      const double piece = across * down * 1e-4 * cosine;
      const double l = (0.2126 * lamp.nits[0] + 0.7152 * lamp.nits[1] + 0.0722 * lamp.nits[2]) * piece;
      for (int k = 0; k < 3; ++k) cd[k] += lamp.nits[k] * piece, at[k] += l * p[k];
      lum += l, area += piece;
    }

  std::string error;
  std::vector<uint8_t> rows(pixels.size() * 2);
  std::memcpy(rows.data(), pixels.data(), rows.size());
  ComPtr<ID3D12Resource> copy, target, view_buffer, fit;
  copy.Attach(gpu.Upload(rows));
  target.Attach(UploadTextureArray(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, 1, {rows},
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
  view_buffer.Attach(gpu.Upload(view));
  fit.Attach(gpu.Uav(256));  // (0: the scene fits)
  ComPtr<ID3D12DescriptorHeap> heap;
  const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 5,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  if (!copy || !target || !view_buffer || !fit || !heap || !lamp_scan::Initialize(gpu.device, &error)) {
    check(false, "the search for lamps: " + error);
    return;
  }
  const UINT step = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(depth, nullptr, cpu);
  cpu.ptr += step;
  gpu.device->CreateUnorderedAccessView(target.Get(), nullptr, nullptr, cpu);
  // Depths where the lamp, or the first columns of it, stands before the wall of our scene, which lacks it.
  struct Before {
    uint32_t columns;
    float by;  // cm
    bool named;
    const char* what;
  };
  const Before befores[] = {{lamp.w, 4, false, "a wall close behind a lamp is taken for the lamp"},
                            {lamp.w * 7 / 10, 20, false, "what a third of a lamp lies on is taken for the lamp"},
                            {lamp.w * 3 / 10, 20, true, "a lamp is not known by what most of it lies on"}};
  ComPtr<ID3D12Resource> depths[std::size(befores)];
  for (size_t i = 0; i < std::size(befores); ++i) {
    std::vector<float> z(size_t{width} * height, near_plane / wall);
    for (uint32_t y = lamp.y; y < lamp.y + lamp.h; ++y)
      for (uint32_t x = lamp.x; x < lamp.x + befores[i].columns; ++x)
        z[size_t{y} * width + x] = near_plane / (wall - befores[i].by);
    std::vector<uint8_t> bytes(z.size() * 4);
    std::memcpy(bytes.data(), z.data(), bytes.size());
    depths[i].Attach(UploadTextureArray(gpu, DXGI_FORMAT_R32_FLOAT, width, height, 1, 1, {bytes}));
    cpu.ptr += step;
    gpu.device->CreateShaderResourceView(depths[i].Get(), nullptr, cpu);
  }

  uint32_t frame = 4;
  double seconds = 1;
  for (const bool own : {false, true}) {
    const std::string which = own ? "the game's picture: " : "our copy of the picture: ";
    lamp_scan::Inputs in;
    in.depth = heap->GetGPUDescriptorHandleForHeapStart();
    if (own) in.picture.ptr = in.depth.ptr + step;
    else in.rows = copy->GetGPUVirtualAddress(), in.rows_pitch = width * 8;
    in.width = width;
    in.height = height;
    in.pre_exposure = 1 / kWhite;
    in.view = view_buffer->GetGPUVirtualAddress();
    in.tlas = tlas;
    in.fit = fit->GetGPUVirtualAddress();
    std::copy_n(camera, 3, in.camera);
    lamp_scan::LookAt({}, {});
    lamp_scan::FoundLamps lamps;
    lamp_scan::FoundLamps::Settings rule;
    rule.still_far *= 1920.0f / static_cast<float>(width);  // (its pixels are so much larger than a game's)
    lamp_scan::Scan scan;
    check(!lamp_scan::Read(frame, &scan), which + "a scan is there before the first");
    double worst_cd = 0, worst_place = 0, worst_area = 0, worst_facing = 0, elsewhere = 0;
    for (int i = 0; i < 8; ++i) {
      in.frame = frame++;
      in.seconds = seconds += 1.0 / 60;
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        check(lamp_scan::Record(list, in), which + "not recorded");
      });
      if (!lamp_scan::Read(frame, &scan) || scan.frame != in.frame) {
        check(false, which + "a scan the GPU is done with is not there");
        return;
      }
      check(!lamp_scan::Read(frame, &scan), which + "a scan comes twice");
      double got_cd[3] = {}, got_at[3] = {}, got_facing[3] = {}, got_lum = 0, got_area = 0;
      for (const lamp_scan::Cell& c : scan.cells) {
        const double l = 0.2126 * c.cd[0] + 0.7152 * c.cd[1] + 0.0722 * c.cd[2];
        float d2 = 0;
        for (int k = 0; k < 3; ++k) {
          const float away = c.place[k] - camera[k] - static_cast<float>(at[k] / lum);
          got_cd[k] += c.cd[k], got_at[k] += l * (double{c.place[k]} - camera[k]), got_facing[k] += c.facing[k];
          d2 += away * away;
        }
        if (d2 > 60 * 60) elsewhere += l;
        got_lum += l, got_area += c.area;
      }
      if (!(got_lum > 0)) {
        check(false, which + "nothing found");
        return;
      }
      for (int k = 0; k < 3; ++k) {
        worst_cd = std::max(worst_cd, std::fabs(got_cd[k] / cd[k] - 1));
        worst_place = std::max(worst_place, std::fabs(got_at[k] / got_lum - at[k] / lum));
        worst_facing = std::max(worst_facing, std::fabs(got_facing[k] / got_lum - (k == 0 ? -1 : 0)));
      }
      worst_area = std::max(worst_area, std::fabs(got_area / area - 1));
      lamps.Take(scan, rule);
    }
    std::printf(
        "Lamps found in %s%.1f cd in %zu cells, off by %.2f%% at the most, its middle by %.1f cm, its size by %.2f%%, "
        "the way it faces by %.3f; %.2f cd elsewhere\n",
        which.c_str(), lum, scan.cells.size(), 100 * worst_cd, worst_place, 100 * worst_area, worst_facing, elsewhere);
    check(worst_cd < 0.01 && worst_area < 0.01, which + "a glowing patch's strength or size");
    check(worst_place < 2.5 && worst_facing < 0.02, which + "a glowing patch's place or the way it faces");
    check(elsewhere == 0, which + "something is found that is no lamp of the place");
    std::vector<lamps::Lamp> given;
    lamps.Give(rule, &given);
    float off = 1e9f;
    if (given.size() == 1) {
      off = 0;
      for (int k = 0; k < 3; ++k) {
        const double want = camera[k] + at[k] / lum - (k == 0 ? rule.before : 0);
        off = std::max(off, static_cast<float>(std::fabs(given[0].position[k] - want)));
      }
    }
    const double times = lamp_scan::FoundLamps::Times(static_cast<float>(area), rule);
    check(given.size() == 1 && off < 3 && std::fabs(lamps::Candela(given[0]) / (lum * times) - 1) < 0.02,
          which + "eight scans of a lamp do not make it one");

    // Its copies: all that are near enough; as many as have room, of more; none of a lamp whose place does not glow, or
    // on something that is none of the environment's.
    lamp_scan::Ask ask;
    ask.id = 77;
    for (int k = 0; k < 3; ++k) ask.glass.place[k] = static_cast<float>(camera[k] + at[k] / lum);
    ask.glass.radius = 40;
    ask.facing[0] = -1;
    const auto copies_of = [&](const lamp_scan::Ask& asks, const std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& descs,
                               uint32_t environment, ID3D12Resource* places) {
      ComPtr<ID3D12Resource> table;
      table.Attach(gpu.Upload(descs));
      in.instances = table->GetGPUVirtualAddress();
      in.instance_count = environment;
      in.places = places != nullptr ? places->GetGPUVirtualAddress() : 0;
      lamp_scan::LookAt({}, {}, asks);
      in.frame = frame++;
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        check(lamp_scan::Record(list, in), which + "not recorded with a lamp asked about");
      });
      check(lamp_scan::Read(frame, &scan) && scan.asked == asks.id, which + "what was asked does not come back");
      in.instances = in.places = 0, in.instance_count = 0;
    };
    // How far the copies found are from those that are there, at the most (cm; a tenth of the way they face).
    const auto worst_of = [&](const std::vector<lamp_scan::Copy>& copies) {
      double worst = 0;
      for (const lamp_scan::Copy& want : copies) {
        double best = 1e9;
        for (const lamp_scan::Copy& got : scan.copies) {
          double apart = 0;
          for (int k = 0; k < 3; ++k)
            apart = std::max({apart, std::fabs(double{got.place[k]} - want.place[k]),
                              10 * std::fabs(double{got.facing[k]} - want.facing[k])});
          best = std::min(best, apart);
        }
        worst = std::max(worst, best);
      }
      return worst;
    };
    const double middle[3] = {at[0] / lum, at[1] / lum, at[2] / lum};
    ask.within = 4000;
    const OtherWalls walls = MakeOtherWalls(200, middle, camera, ask.within);
    copies_of(ask, walls.descs, static_cast<uint32_t>(walls.descs.size()), nullptr);
    const double worst = worst_of(walls.copies);
    std::printf("  %zu copies of it among %zu others, %zu found, off by %.3f cm at the most\n", walls.copies.size(),
                walls.descs.size() - 1, scan.copies.size(), worst);
    check(scan.named && !scan.prop && walls.copies.size() > 20 && scan.copies.size() == walls.copies.size() &&
              scan.all_copies == walls.copies.size() && worst < 0.1,
          which + "a lamp's copies");
    // Where it stands before the wall the wall is no lamp, and has no copies.
    const D3D12_GPU_DESCRIPTOR_HANDLE own_depth = in.depth;
    for (size_t i = 0; i < std::size(befores); ++i) {
      in.depth.ptr = own_depth.ptr + (2 + i) * step;
      copies_of(ask, walls.descs, static_cast<uint32_t>(walls.descs.size()), nullptr);
      check(scan.named == befores[i].named && scan.copies.size() == (befores[i].named ? walls.copies.size() : 0),
            which + befores[i].what);
    }
    in.depth = own_depth;
    // As a prop: our scene has none of the environment's then.
    const OtherProps props = MakeOtherProps(middle, camera, ask.within);
    ComPtr<ID3D12Resource> places_table;
    places_table.Attach(gpu.Upload(props.table));
    copies_of(ask, props.descs, 0, places_table.Get());
    const double worst_prop = worst_of(props.copies);
    std::printf("  on a prop %zu copies of it, %zu found, off by %.3f cm at the most\n", props.copies.size(),
                scan.copies.size(), worst_prop);
    check(scan.named && scan.prop && props.copies.size() > 15 && scan.copies.size() == props.copies.size() &&
              scan.all_copies == props.copies.size() && worst_prop < 0.1,
          which + "the copies of a lamp that is a prop");
    copies_of(ask, props.descs, 0, nullptr);
    check(!scan.named && scan.prop && scan.copies.empty(), which + "a prop has copies without the game's table");
    lamp_scan::Ask far_ask = ask;
    far_ask.within = 1e6f;
    const OtherWalls many = MakeOtherWalls(900, middle, camera, far_ask.within);
    copies_of(far_ask, many.descs, static_cast<uint32_t>(many.descs.size()), nullptr);
    check(scan.all_copies == many.copies.size() && scan.copies.size() == FF7RT_SCAN_MOST_COPIES &&
              many.copies.size() > FF7RT_SCAN_MOST_COPIES,
          which + "more copies than have room");
    lamp_scan::Ask dark_ask = ask;
    dark_ask.glass.place[1] -= 150;
    copies_of(dark_ask, walls.descs, static_cast<uint32_t>(walls.descs.size()), places_table.Get());
    check(!scan.named && scan.copies.empty(), which + "a place that does not glow has copies");
    lamp_scan::LookAt({}, {}, {});
    in.frame = frame++;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ID3D12DescriptorHeap* heaps[] = {heap.Get()};
      list->SetDescriptorHeaps(1, heaps);
      lamp_scan::Record(list, in);
    });
    check(lamp_scan::Read(frame, &scan) && scan.asked == 0 && scan.copies.empty(), which + "copies nobody asked for");

    // Places: on the wall, behind it, beside the picture, behind the camera, and in the air before the wall.
    std::vector<lamp_scan::Look> looks;
    std::vector<uint32_t> ids;
    const float places[][3] = {
        {wall, 30, 20}, {wall + 300, 30, 20}, {wall, 700, 0}, {-wall, 0, 0}, {wall - 200, 30, 20}};
    for (const auto& p : places) {
      looks.push_back({{camera[0] + p[0], camera[1] + p[1], camera[2] + p[2]}, 10});
      ids.push_back(100 + static_cast<uint32_t>(looks.size()));
    }
    lamp_scan::LookAt(looks, ids);
    in.frame = frame++;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ID3D12DescriptorHeap* heaps[] = {heap.Get()};
      list->SetDescriptorHeaps(1, heaps);
      check(lamp_scan::Record(list, in), which + "not recorded with places to look at");
    });
    constexpr uint32_t kAll = FF7RT_SCAN_POINTS;
    const bool there = lamp_scan::Read(frame, &scan);
    check(there && scan.ids == ids && scan.seen == std::vector<uint32_t>{kAll, 0, 0, 0, kAll},
          which + "the places looked at are not seen as they are");
    if (there && scan.seen.size() == 5)
      std::printf(
          "  of %u points seen: on the wall %u, behind it %u, beside the picture %u, behind the camera %u, "
          "before the wall %u\n",
          kAll, scan.seen[0], scan.seen[1], scan.seen[2], scan.seen[3], scan.seen[4]);
  }
  // A frame that does not fit the scene: neither lamps nor places.
  ComPtr<ID3D12Resource> other;
  other.Attach(gpu.Uav(256, 1));
  lamp_scan::Inputs in;
  in.depth = heap->GetGPUDescriptorHandleForHeapStart();
  in.rows = copy->GetGPUVirtualAddress(), in.rows_pitch = width * 8;
  in.width = width, in.height = height;
  in.pre_exposure = 1 / kWhite;
  in.view = view_buffer->GetGPUVirtualAddress();
  in.tlas = tlas;
  in.fit = other->GetGPUVirtualAddress();
  in.frame = frame++;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    lamp_scan::Record(list, in);
  });
  lamp_scan::Scan scan;
  const bool there = lamp_scan::Read(frame, &scan);
  check(there && scan.cells.empty() && std::count(scan.seen.begin(), scan.seen.end(), 0u) == 5,
        "the search for lamps looks at a frame that is not of our scene");
  // Scans not read in time: the last ones come, in their order.
  in.fit = fit->GetGPUVirtualAddress();
  for (int i = 0; i < 7; ++i) {
    in.frame = frame++;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ID3D12DescriptorHeap* heaps[] = {heap.Get()};
      list->SetDescriptorHeaps(1, heaps);
      lamp_scan::Record(list, in);
    });
  }
  uint32_t read = 0;
  bool in_order = true;
  for (uint32_t last = 0; lamp_scan::Read(frame, &scan); last = scan.frame, ++read)
    in_order = in_order && scan.frame > last && !scan.cells.empty();
  check(read >= 3 && in_order && scan.frame == frame - 1, "scans read late do not come in their order");
  lamp_scan::Shutdown();
}

}  // namespace ff7rt::test
