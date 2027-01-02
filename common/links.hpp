// The calls between our add-ons (docs/one-addon.md, step 3a): each a function one add-on exports and another calls.
// Here are their types, the add-on that gives each, and how a caller finds it: as separate add-ons, in the other
// add-on's DLL by its file name, once that add-on has loaded. In the combined add-on (step 4) each part fills the
// links it gives with its own functions before any part loads (PartEntry::link, common/addon.hpp); a part left to its
// separate add-on is looked for in that file as before. Each exporting file checks its export against the type here,
// so the two sides cannot drift apart:
//   static_assert(std::is_same_v<decltype(&FF7NM_CameraCuts), ff7r::links::CameraCutsFn>);
// Include <windows.h> before this header.
// SPDX-License-Identifier: MIT
#pragma once

#ifndef _WINDOWS_
#error "include <windows.h> before common/links.hpp"
#endif

namespace ff7r::links {

// Frame Limit supplies the Reflex ceiling (0 leaves the game's FG options alone).
// NPC Motion returns the active ceiling and Streamline's VSync capability.
using DynamicFgFn = int (*)(int ceiling, bool* vsync);
// Separate export so older standalone add-ons keep their original calling convention.
// 1 suspends interpolation. 2..6 request fixed ratios. The options thread reports what it accepted.
using AdaptiveFgFn = int (*)(int ceiling, int multiplier, int* maximum, int* applied, bool* vsync);
constexpr int kFgUnavailable = -1, kFgDeclined = -2, kFgWaiting = -3;

// Let fast scenes render past the generation target at 1x. Asking for the full ceiling
// can make Streamline choose 2x and Reflex cut the simulation rate in half.
constexpr int GenerationTarget(int ceiling) {
  return ceiling > 100 ? 100 : ceiling;
}

// NPC Motion: how many camera cuts the game has made (runs of DLSS evaluations with its history reset, counted at each
// run's first: the pause menu's opening and its close one each), and whether the latest evaluation had its history
// reset (the cut's run goes on). Ray Tracing reads both each present.
using CameraCutsFn = unsigned long long (*)();
using InCameraCutFn = bool (*)();
// NPC Motion, for tests: Ray Reconstruction's next evaluation starts its history anew, as the first after a camera cut
// of the game's does. Ray Tracing's capture step toggle `cut` calls it.
using TestCutFn = void (*)();
// Diagnostic only. Resolve shader-visible slots through NPC Motion's existing mirror. Handles
// are observations of the source views and do not retain them or their resources.
using MeshViewsFn = void (*)(void* device, unsigned long long table, unsigned count, unsigned long long* views);
// NPC Motion: how many evaluations Ray Reconstruction has made; through `dlss` how many DLSS evaluations the game has
// made in all (Ray Reconstruction's and its super resolution's), through `wanted` whether it is on. Ray Tracing reads
// them each present: its lighting is noise without Ray Reconstruction, so it stays off while that does not run
// (RayTracing/docs/plan.md, stage 8).
using RayReconstructionRunsFn = unsigned long long (*)(unsigned long long* dlss, bool* wanted);
// NPC Motion: why Ray Reconstruction does not run, one line of at most `size` bytes with its 0, for Ray Tracing's log
// line when its lighting stays off. Takes Ray Reconstruction's lock: not for every present.
using RayReconstructionWhyNotFn = void (*)(char* text, int size);
// Ray Tracing: whether the player has its lighting on: a mode with something in it to light, not switched off by its
// key. It needs Ray Reconstruction then, and only then: with NPC Motion's RayReconstruction=-1 that runs while this
// says so, and the game keeps its own DLSS, 2 ms a frame cheaper at 4K, while it does not. Read each present.
using LightingWantedFn = bool (*)();
// Ray Tracing: its reflections' specular hit distance texture and the count of its writes, nonzero while it has one.
// NPC Motion gives it to Ray Reconstruction.
// Successful acquire transfers one COM reference to the consumer.
using AcquireHitDistanceFn = int (*)(void** texture, unsigned long long* stamp);
using SpecularHitDistanceFn = int (*)(void** texture, unsigned long long* stamp);
// Ray Tracing: Ray Reconstruction's screen-space subsurface scattering guide, made at the game's subsurface pass, and
// the count of its writes; nonzero while it has one. A call also asks for the next frames' guides (none is made
// unasked). NPC Motion gives it to Ray Reconstruction when the count has moved on since its last evaluation.
using SubsurfaceGuideFn = int (*)(void** texture, unsigned long long* stamp);
// The acquire form transfers one COM reference on success.
using AcquireSubsurfaceGuideFn = int (*)(void** texture, unsigned long long* stamp);
// Ray Tracing: Ray Reconstruction's guide for what the game blurred before it (a cutscene's depth of field, the motion
// blur), made on `list` from `color`, the upscaler's input as the evaluation gets it; null for a frame without a blur
// or before it was asked for once. NPC Motion calls it just before each evaluation of Ray Reconstruction. The list's
// heap and compute state are others after it.
using BlurGuideFn = void* (*)(void* list, void* color);
// The acquire form transfers one COM reference on success.
using AcquireBlurGuideFn = void* (*)(void* list, void* color);
// Ray Tracing: the colour as it was before the game's motion blur, in place of `color`, the upscaler's input: a texture
// of its size, readable by a compute shader; null where that input is not a motion blur's. NPC Motion gives it to Ray
// Reconstruction, and then has the same blur made of its picture by MotionBlurFn: `picture`, the whole of a texture, in
// place, in UNORDERED_ACCESS before and after; false where it was not made. The list's heap and compute state are
// others after both.
using BeforeMotionBlurFn = void* (*)(void* list, void* color);
// The acquire form transfers one COM reference on success.
using AcquireBeforeMotionBlurFn = void* (*)(void* list, void* color);
using MotionBlurFn = bool (*)(void* list, void* picture, unsigned width, unsigned height);
// After successful reconstruction and any blur, with the whole picture still in UNORDERED_ACCESS.
using ReconstructedGlareFn = void (*)(void* list, void* picture, unsigned width, unsigned height);
// Ray Tracing: a look at the finished scene colour, its light times `pre_exposure`, and the scene's depth (both
// readable by a compute shader, width x height from their corner), for the light of a sky that no sun tells of. NPC
// Motion calls it on the command list just before each evaluation of Ray Reconstruction. The list's compute state is
// another after it.
using SceneShownFn = void (*)(void* list, void* color, void* depth, unsigned width, unsigned height,
                              float pre_exposure);
// Vegetation and Hair Fix: its copy of the scene colour before this frame's soft edges, made in the DXGI format asked
// for, and the scene colour it copied; nonzero when a copy was taken since the last call. NPC Motion gives it to Ray
// Reconstruction as the colour before transparency, once at each evaluation.
using ColorBeforeSoftEdgesFn = int (*)(int format, void** texture, void** scene);

// Where a link stands: its add-on not loaded, loaded without the export (a build from before the link), or found.
enum class Found { kNotLoaded, kNoExport, kYes };

template <typename Fn>
struct Link {
  const wchar_t* file;  // the exporting add-on's DLL
  const char* name;     // its export
  Fn fn = nullptr;      // once found

  // Looks for the export until it is found, then keeps it: ReShade loads the add-ons one after another, so a caller
  // may ask before the other add-on has loaded.
  Found Find() {
    if (fn != nullptr) return Found::kYes;
    const HMODULE module = GetModuleHandleW(file);
    if (module == nullptr) return Found::kNotLoaded;
    fn = reinterpret_cast<Fn>(GetProcAddress(module, name));
    return fn != nullptr ? Found::kYes : Found::kNoExport;
  }
};

inline Link<DynamicFgFn>& DynamicFg() {
  static Link<DynamicFgFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_DynamicFg"};
  return link;
}

inline Link<AdaptiveFgFn>& AdaptiveFg() {
  static Link<AdaptiveFgFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_AdaptiveFg"};
  return link;
}

inline Link<CameraCutsFn>& CameraCuts() {
  static Link<CameraCutsFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_CameraCuts"};
  return link;
}

inline Link<InCameraCutFn>& InCameraCut() {
  static Link<InCameraCutFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_InCameraCut"};
  return link;
}

inline Link<MeshViewsFn>& MeshViews() {
  static Link<MeshViewsFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_MeshViews"};
  return link;
}

inline Link<TestCutFn>& TestCut() {
  static Link<TestCutFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_TestCut"};
  return link;
}

inline Link<RayReconstructionRunsFn>& RayReconstructionRuns() {
  static Link<RayReconstructionRunsFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_RayReconstructionRuns"};
  return link;
}

inline Link<RayReconstructionWhyNotFn>& RayReconstructionWhyNot() {
  static Link<RayReconstructionWhyNotFn> link{L"FF7RebirthNpcMotion.addon64", "FF7NM_RayReconstructionWhyNot"};
  return link;
}

inline Link<LightingWantedFn>& LightingWanted() {
  static Link<LightingWantedFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_LightingWanted"};
  return link;
}

inline Link<AcquireHitDistanceFn>& AcquireHitDistance() {
  static Link<AcquireHitDistanceFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_AcquireHitDistance"};
  return link;
}

inline Link<SpecularHitDistanceFn>& SpecularHitDistance() {
  static Link<SpecularHitDistanceFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_SpecularHitDistance"};
  return link;
}

inline Link<SubsurfaceGuideFn>& SubsurfaceGuide() {
  static Link<SubsurfaceGuideFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_SubsurfaceGuide"};
  return link;
}

inline Link<AcquireSubsurfaceGuideFn>& AcquireSubsurfaceGuide() {
  static Link<AcquireSubsurfaceGuideFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_AcquireSubsurfaceGuide"};
  return link;
}

inline Link<SceneShownFn>& SceneShown() {
  static Link<SceneShownFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_SceneShown"};
  return link;
}

inline Link<BlurGuideFn>& BlurGuide() {
  static Link<BlurGuideFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_BlurGuide"};
  return link;
}

inline Link<AcquireBlurGuideFn>& AcquireBlurGuide() {
  static Link<AcquireBlurGuideFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_AcquireBlurGuide"};
  return link;
}

inline Link<BeforeMotionBlurFn>& BeforeMotionBlur() {
  static Link<BeforeMotionBlurFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_BeforeMotionBlur"};
  return link;
}

inline Link<AcquireBeforeMotionBlurFn>& AcquireBeforeMotionBlur() {
  static Link<AcquireBeforeMotionBlurFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_AcquireBeforeMotionBlur"};
  return link;
}

inline Link<ReconstructedGlareFn>& ReconstructedGlare() {
  static Link<ReconstructedGlareFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_ReconstructedGlare"};
  return link;
}

inline Link<MotionBlurFn>& MotionBlur() {
  static Link<MotionBlurFn> link{L"FF7RebirthRayTracing.addon64", "FF7RT_MotionBlur"};
  return link;
}

// The caller owns one reference to the returned texture, never to the scene.
// A zero cutoff means the visible shader still dithers. Only the combined
// renderer uses the live value, so an absent link retains the ordinary mask.
using SceneryCutoffFn = float (*)();
inline Link<SceneryCutoffFn>& SceneryCutoff() {
  static Link<SceneryCutoffFn> link{L"FF7RebirthVegetationAndHairFix.addon64", "FF7VH_SceneryCutoff"};
  return link;
}

inline Link<ColorBeforeSoftEdgesFn>& AcquireColorBeforeSoftEdges() {
  static Link<ColorBeforeSoftEdgesFn> link{L"FF7RebirthVegetationAndHairFix.addon64",
                                           "FF7VH_AcquireColorBeforeSoftEdges"};
  return link;
}

inline Link<ColorBeforeSoftEdgesFn>& ColorBeforeSoftEdges() {
  static Link<ColorBeforeSoftEdgesFn> link{L"FF7RebirthVegetationAndHairFix.addon64", "FF7VH_ColorBeforeSoftEdges"};
  return link;
}

}  // namespace ff7r::links
