// Exercise private hooks with a fake Streamline runtime without exporting a test API or starting D3D.
// SPDX-License-Identifier: MIT
#include "dlss_fg.cpp"

namespace npcmotion::dlss_fg {
namespace {
sl::DLSSGOptions received;
sl::ReflexOptions pacing;
bool supported = true, vsync = false, reject_fg = false, reject_limit = false;
sl::Result option_result = sl::Result::eOk;
uint32_t max_generated = 5;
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
  state.numFramesToGenerateMax = max_generated;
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
  if (reject_fg && opt.structVersion == 5) return error;
  received = opt;
  return option_result;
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
  tick(0);
  option_result = sl::Result::eWarnOutOfVRAM;
  Check(DLSSGSetOptionsHook({}, game) == option_result && received.structVersion == 4 && g_last_uir_sent,
        "repeat warning preserves Preset B and the warning");
  // An accepted HUD request belongs to the viewport and its buffer layout.
  // A warning after a display change is the first response for the new setup.
  auto changed = [&](const char* what, auto edit) {
    option_result = sl::Result::eOk;
    tick(0);
    sl::ViewportHandle view{};
    auto options = game;
    edit(view, options);
    option_result = sl::Result::eWarnOutOfVRAM;
    Check(DLSSGSetOptionsHook(view, options) == option_result && received.structVersion == 3 && !g_last_uir_sent, what);
    option_result = sl::Result::eOk;
  };
  changed("new viewport", [](auto& view, auto&) { view.value = 1; });
  changed("new HDR format", [](auto&, auto& opt) { opt.colorBufferFormat = 24; });
  changed("new HUD format", [](auto&, auto& opt) { opt.uiBufferFormat = 28; });
  changed("new scene size", [](auto&, auto& opt) { opt.mvecDepthWidth = 1920; });
  changed("new presentation size", [](auto&, auto& opt) { opt.colorHeight = 2160; });
  changed("new scaling size", [](auto&, auto& opt) { opt.dynamicResHeight = 1080; });
  changed("new swap chain layout", [](auto&, auto& opt) { opt.numBackBuffers = 3; });
  changed("new depth format", [](auto&, auto& opt) { opt.depthBufferFormat = 40; });
  changed("new vector format", [](auto&, auto& opt) { opt.mvecBufferFormat = 34; });
  changed("new compositing format", [](auto&, auto& opt) { opt.hudLessBufferFormat = 10; });
  changed("new queue",
          [](auto&, auto& opt) { opt.queueParallelismMode = sl::DLSSGQueueParallelismMode::eBlockNoClientQueues; });
  tick(0);
  option_result = sl::Result::eWarnOutOfVRAM;
  for (int retry = 0; retry < 100; ++retry)
    Check(DLSSGSetOptionsHook({}, game) == option_result && received.structVersion == 4 && g_last_uir_sent,
          "unchanged layout stays accepted throughout a warning burst");
  option_result = error;
  Check(DLSSGSetOptionsHook({}, game) == error && received.structVersion == 3 && !g_last_uir_sent,
        "an error still retries game options");
  option_result = sl::Result::eWarnOutOfVRAM;
  Check(DLSSGSetOptionsHook({}, game) == option_result && received.structVersion == 3 && !g_last_uir_sent,
        "warning alone cannot enable UI recomposition");
  option_result = sl::Result::eOk;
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
  int maximum = 0, applied = 0;
  auto adapt = [&](int multiplier) {
    AdaptiveFg(226, multiplier, &maximum, &applied, &sync);
    Check(DLSSGSetOptionsHook({}, game) == sl::Result::eOk, "adaptive options or original accepted");
    ReflexSleepHook({});
    return AdaptiveFg(226, multiplier, &maximum, &applied, &sync);
  };
  const int before_adapt = probes;
  Check(adapt(1) == 226 && maximum == 6 && applied == 1 && received.mode == eOff && received.flags == (18 | 8) &&
            pacing.frameLimitUs == 4425,
        "1x retains FG resources and maintains the independent Reflex ceiling");
  option_result = sl::Result::eWarnOutOfVRAM;
  Check(DLSSGSetOptionsHook({}, game) == option_result && g_applied == 1 && g_dynamic == 226 && !g_last_uir_sent,
        "accepted 1x survives repeated warnings without UI recomposition");
  option_result = sl::Result::eOk;
  adapt(2);
  option_result = sl::Result::eWarnOutOfVRAM;
  Check(DLSSGSetOptionsHook({}, game) == option_result && received.structVersion == 5 && g_last_uir_sent &&
            g_applied == 2 && g_dynamic == 226,
        "repeat warning preserves adaptive ratio with Preset B");
  option_result = sl::Result::eOk;
  const int cap_changes = updates;
  for (int i = 2; i <= 6; ++i) {
    Check(adapt(i) == 226 && received.mode == eOn && applied == i &&
              received.numFramesToGenerate == static_cast<uint32_t>(i - 1) && received.flags == 18 &&
              received.enableUserInterfaceRecomposition == sl::eTrue,
          "use fixed Streamline ratios while retaining game flags and Preset B");
  }
  Check(probes == before_adapt && updates == cap_changes, "switches need no new probe or cap change");
  Check(tick(144) == 144 && received.mode == eDynamic && received.dynamicTargetFrameRate == 100,
        "resume NVIDIA Dynamic without bouncing FG");
  adapt(1);
  game.mode = eOff;
  Check(
      adapt(3) == 0 && !applied && !maximum && received.mode == eOff && received.flags == 2 && pacing.frameLimitUs == 0,
      "game off wins even after retained 1x");
  game.mode = eOn;
  max_generated = 2;
  Check(adapt(6) == 226 && maximum == 3 && applied == 3 && received.numFramesToGenerate == 2,
        "clamp to device capability");
  reject_fg = true;
  Check(adapt(2) < 0 && !applied && received.structVersion == 4 && received.numFramesToGenerate == 1 &&
            pacing.frameLimitUs == 0,
        "rejected switch restores game options and limiter");
  reject_fg = false;
  tick(0);
  max_generated = 0;
  Check(adapt(2) < 0 && received.structVersion == 4, "do not assume a maximum");
  tick(0);
  max_generated = 5;
  adapt(2);
  game.mode = eOff;
  Check(tick(144) == 0 && pacing.frameLimitUs == 0 && !sync, "restore game pacing when FG turns off");
  game.structVersion = 6;
  game.mode = eOn;
  Check(tick(144) < 0 && received.structVersion == 6 && received.mode == eOn, "pass future options through");
  game.structVersion = 3;
  option_result = sl::Result::eWarnOutOfVRAM;
  Check(DLSSGSetOptionsHook({}, game) == option_result && !g_last_uir_sent && received.structVersion == 3,
        "return from an unknown version needs a new acceptance");
  option_result = sl::Result::eOk;
  tick(0);
  Check(adapt(2) == 226 && applied == 2, "resume Adaptive after a known good request");
  game.colorWidth = 3840;
  option_result = sl::Result::eWarnOutOfVRAM;
  Check(DLSSGSetOptionsHook({}, game) == option_result && !g_last_uir_sent && !g_applied && g_dynamic < 0 &&
            received.structVersion == 3 && received.colorWidth == 3840,
        "Adaptive fallback preserves new game size on first warning");
  option_result = sl::Result::eOk;
  Check(tick(0) == 0 && !pacing.frameLimitUs, "release the Reflex ceiling after the display change");
  g_sdr.width = 1920;
  g_pending_sdr = g_sdr.pending = 41;
  Check(g_sdr.Available(41) && !g_sdr.Available(42), "unsubmitted SDR recording escaped");
  EndRecording(40, false);
  Check(g_sdr.width == 1920, "old reset cleared replacement SDR");
  EndRecording(41, false);
  Check(!g_sdr.width, "discarded SDR retained");
  g_sdr.width = 1920;
  g_pending_sdr = g_sdr.pending = 42;
  EndRecording(42, true);
  EndRecording(42, false);
  Check(g_sdr.width && g_sdr.Available(43), "submitted SDR lost on list reuse");
  SetHdrUiAlpha(false);
  SetHdrUiAlpha(true);
  Check(!g_sdr.width, "same-size SDR survived disable");
  if (!failures) std::puts("Dynamic FG and Reflex checks passed");
  return failures != 0;
}
}  // namespace npcmotion::dlss_fg

int main() {
  return npcmotion::dlss_fg::TestDynamicFg();
}
