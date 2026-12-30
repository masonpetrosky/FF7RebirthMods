// CPU mirror guard for the base pass wind streams.
// SPDX-License-Identifier: MIT

#include "mesh_views.hpp"

int main() {
  using namespace ff7rt;
  using namespace ff7rt::mesh_views;
  constexpr auto shader = "02fee41a3fe1dd139a7688e274a1609b";
  static_assert(WindLayout(PassKind::kBase, shader));
  static_assert(!WindLayout(PassKind::kShadowMesh, shader));
  static_assert(!WindLayout(PassKind::kBase, "1ba4e94389b0a05a5cb63efe88262ba4"));
  Registry registry;
  Trace trace;
  trace.wind = std::make_shared<Wind>();
  Wind& wind = *trace.wind;
  Wind::Slots handles{};
  constexpr uint32_t element = kCount - 1;
  for (uint32_t s = 0; s < Wind::streams; ++s) {
    wind.tables[s] = 100 + s;
    handles[kCount * s + element] = 10 + s;
    registry.Create(20 + s, 4096);
    registry.Bind(10 + s, 20 + s, 0, 0, 4096);
  }
  registry.ReadWind(handles, wind.draw);
  registry.ReadWind(handles, wind.replay);
  if (wind.Stable(element)) return 1;
  registry.Submit(trace);
  if (wind.Stable(element) != 7 || wind.Stable(0) || wind.Stable(kCount)) return 2;
  // A changed view of the same allocation between draw and replay.
  registry.Bind(10, 20, 0, 256, 3840);
  registry.ReadWind(handles, wind.replay);
  registry.Submit(trace);
  if (wind.Stable(element) != 6 || wind.Describe(element).find("changed from") == std::string::npos) return 3;
  // A handle that points at another buffer by submission.
  registry.Bind(11, 22, 0, 0, 4096);
  registry.Submit(trace);
  if (wind.Stable(element) != 4) return 4;
  // Same buffer address, different lifetime, no view creation.
  registry.Destroy(22);
  registry.Create(22, 4096);
  registry.Submit(trace);
  if (wind.Stable(element)) return 5;
  std::puts("Wind view lifetime checks passed");
  return 0;
}
