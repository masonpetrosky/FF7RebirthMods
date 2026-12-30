// What glows in the game's picture, found on the GPU in every frame (lamp_scan.hlsl) and read back a few frames later,
// for the lamps the game gives no light of their own (found_lamps.hpp). It looks at the picture after the base pass and
// before the first lamp: what is bright then glows by itself.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>
#include <vector>

#include "lamps/found_lamps.hpp"

namespace ff7rt::lamp_scan {

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {};  // the scene's, in the heap bound
  // The picture: the game's own target there, writable; or a copy of it, its rows `rows_pitch` bytes apart, readable.
  D3D12_GPU_DESCRIPTOR_HANDLE picture = {};
  D3D12_GPU_VIRTUAL_ADDRESS rows = 0;
  uint32_t rows_pitch = 0;
  uint32_t width = 0, height = 0;
  float pre_exposure = 0;
  // The game's View; the scene (ours); scene_fit.hpp's verdict. With `prev_fits` the picture has the game's lamps in it
  // where the frame before did not fit, and is not looked at then.
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, tlas = 0, fit = 0;
  bool prev_fits = false;
  D3D12_GPU_VIRTUAL_ADDRESS instances = 0;  // the scene's, readable, the environment's first (0: no copies are found)
  uint32_t instance_count = 0;              // how many of the environment's there are
  D3D12_GPU_VIRTUAL_ADDRESS places = 0;     // the game's props, readable (scene_places.h; 0: none of a prop is found)
  uint32_t frame = 0;                       // the game's
  float camera[3] = {};                     // world, cm
  double seconds = 0;
};
// Records a scan (the compute state is the caller's to put back). False: none was.
bool Record(ID3D12GraphicsCommandList* list, const Inputs& in);
// Where the scans recorded from now on look too, and whose places those are (FoundLamps::Looks); and the lamp whose
// copies the next one of them finds (FoundLamps::Asks).
void LookAt(const std::vector<Look>& looks, const std::vector<uint32_t>& ids, const Ask& ask = {});
// The next scan the GPU is done with, in their order (`frame`: the game's now). Its `cut` is the caller's to say.
bool Read(uint32_t frame, Scan* out);

}  // namespace ff7rt::lamp_scan
