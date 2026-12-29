// Exercise private hooks with a fake Streamline runtime without exporting a test API or starting D3D.
// SPDX-License-Identifier: MIT
#include "dlss_fg.cpp"

namespace npcmotion::dlss_fg {
namespace {
sl::DLSSGOptions received;
sl::ReflexOptions pacing;
bool supported = true, vsync = false, reject_fg = false, reject_limit = false;
int failures = 0, probes = 0, requests = 0, updates = 0;
constexpr auto error = static_cast<sl::Result>(1);

void Check(bool ok, const char* name) {
  if (!ok) {
    ++failures;
    std::printf("FAIL %s\n", name);
  }
}

sl::Result State(const sl::ViewportHandle&, sl::DLSSGState& state, const sl::DLSSGOptions*) {
  ++probes;
  Check(state.structVersion == 4, "query v4 support");
  state.bIsDynamicMFGSupported = supported ? sl::eTrue : sl::eFalse;
  state.bIsVsyncSupportAvailable = vsync ? sl::eTrue : sl::eFalse;
  return sl::Result::eOk;
}

sl::Result Feature(sl::Feature feature, const char* name, void*& fn) {
  if (feature != sl::kFeatureDLSS_G || std::strcmp(name, "slDLSSGGetState") != 0) return error;
  fn = reinterpret_cast<void*>(&State);
  return sl::Result::eOk;
}

sl::Result Options(const sl::ViewportHandle&, const sl::DLSSGOptions& opt) {
  if (opt.mode == sl::DLSSGMode::eDynamic) {
    ++requests;
    if (reject_fg) return error;
  }
  received = opt;
  return sl::Result::eOk;
}

sl::Result Pace(const sl::ReflexOptions& opt) {
  ++updates;
  if (reject_limit && opt.frameLimitUs) return error;
  pacing = opt;
  return sl::Result::eOk;
}

sl::Result SleepFrame(const sl::FrameToken&) {
  return sl::Result::eOk;
}
}  // namespace

int TestDynamicFg() {
  g_orig_get_feature_fn = Feature;
  g_orig_dlssg_set_options = Options;
  g_orig_reflex_set_options = Pace;
  g_orig_reflex_sleep = SleepFrame;
  sl::DLSSGOptions game;
  game.structVersion = 3;
  game.flags = 2;
  sl::ReflexOptions reflex;
  reflex.structVersion = 1;
  reflex.mode = 1;
  reflex.virtualKey = 124;
  ReflexSetOptionsHook(reflex);
  bool sync = false;
  auto tick = [&](int target) {
    DynamicFg(target, &sync);
    Check(DLSSGSetOptionsHook({}, game) == sl::Result::eOk, "game options accepted");
    ReflexSleepHook({});
    return DynamicFg(target, &sync);
  };
  using enum sl::DLSSGMode;
  Check(tick(144) == 0 && received.mode == eOff && !probes, "never start FG for the player");
  game.mode = eOn;
  Check(tick(144) < 0 && received.structVersion == 3 && !probes, "stock runtime retains game options");
  g_dynamic_runtime = g_uir_supported = true;
  Check(tick(144) == 144 && !sync && received.mode == eDynamic && received.structVersion == 5 &&
            received.dynamicTargetFrameRate == 100 && received.enableUserInterfaceRecomposition == sl::eTrue &&
            received.flags == 18,
        "target 100 with room to render faster at 1x, retaining Preset B without VSync");
  Check(pacing.frameLimitUs == 6945 && pacing.mode == 1 && pacing.virtualKey == 124, "keep Reflex options");
  Check(tick(144) == 144 && probes == 1 && updates == 2, "steady state avoids new probes and cap changes");
  Check(tick(90) == 90 && pacing.frameLimitUs == 11112 && received.dynamicTargetFrameRate == 90,
        "a lower ceiling also lowers the generation target");
  reflex.frameLimitUs = 12000;
  ReflexSetOptionsHook(reflex);
  Check(pacing.frameLimitUs == 12000, "preserve stricter Reflex limit");
  Check(tick(0) == 0 && received.mode == eOn && pacing.frameLimitUs == 12000, "resume fixed generation");
  reflex.frameLimitUs = 0;
  ReflexSetOptionsHook(reflex);
  supported = false;
  Check(tick(144) < 0 && received.mode == eOn && pacing.frameLimitUs == 0, "unsupported GPU");
  tick(0);
  supported = vsync = true;
  reject_fg = true;
  const int before = requests;
  Check(tick(144) < 0 && tick(144) < 0 && requests == before + 1 && !sync && received.structVersion == 4,
        "driver refusal keeps Preset B and stops retries");
  tick(0);
  reject_fg = false;
  reject_limit = true;
  tick(144);
  Check(tick(144) < 0 && !sync && received.mode == eOn && pacing.frameLimitUs == 0, "Reflex refusal restores fixed FG");
  tick(0);
  reject_limit = false;
  Check(tick(144) == 144 && sync, "report VSync only with runtime support");
  game.mode = eOff;
  Check(tick(144) == 0 && pacing.frameLimitUs == 0 && !sync, "restore game pacing when FG turns off");
  game.structVersion = 6;
  game.mode = eOn;
  Check(tick(144) < 0 && received.structVersion == 6 && received.mode == eOn, "pass future options through");
  if (!failures) std::puts("Dynamic FG and Reflex checks passed");
  return failures != 0;
}
}  // namespace npcmotion::dlss_fg

int main() {
  return npcmotion::dlss_fg::TestDynamicFg();
}
