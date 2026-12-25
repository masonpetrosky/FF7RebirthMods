// What our passes at the game's composite find bound there, of a dumped one (dispatch_harness.hpp): the bakes with the
// pictures of their surroundings, and the view's surfaces (bake_grid.hpp, VoteInputs; the add-on's: AtCompositeVotes).
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <string>

#include "bake_grid.hpp"
#include "common/dxc.hpp"
#include "dispatch_harness.hpp"

namespace ff7rt::test {

// False, with why, when the composite's shader is not as we know it or one of the bindings is not in the dump.
inline bool BoundAtComposite(const ff7r::Dxc& dxc, const DispatchHarness& composite, bake_grid::VoteInputs* in,
                             std::string* why) {
  bake_grid::Bindings bindings;
  if (!bake_grid::Describe(dxc, composite.shader().data(), composite.shader().size(), bake_grid::Reader::kComposite,
                           &bindings, why))
    return false;
  const auto handle = [&](uint32_t reg, uint32_t space, D3D12_GPU_DESCRIPTOR_HANDLE* to) {
    uint32_t param = 0, slot = 0;
    if (!composite.SlotOf("srv", reg, space, &param, &slot)) return false;
    *to = composite.SlotHandle(param, slot);
    return true;
  };
  bool bound = true;
  for (uint32_t t = 0; t < bake_grid::kTables; ++t)
    bound = bound && handle(bindings.tables[t].reg, bindings.tables[t].space, &in->bakes.tables[t]);
  bound = bound && handle(8, 0, &in->depth) && handle(3, 0, &in->gbuffer_a) && handle(4, 0, &in->gbuffer_b) &&
          handle(6, 0, &in->gbuffer_d);
  in->bakes.globals = composite.CbvAddress(bindings.globals.reg, bindings.globals.space);
  in->bakes.scene_info = composite.CbvAddress(bindings.scene_info.reg, bindings.scene_info.space);
  in->bakes.view = composite.CbvAddress(1, 0);
  if (bound && in->bakes.globals != 0 && in->bakes.scene_info != 0 && in->bakes.view != 0) return true;
  *why = "one of the composite's bindings is not in the dump";
  return false;
}

}  // namespace ff7rt::test
