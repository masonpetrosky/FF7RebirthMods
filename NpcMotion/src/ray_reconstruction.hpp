// DLSS Ray Reconstruction in place of the game's DLSS Super Resolution (docs/ray-reconstruction.md).
//
// The game evaluates super resolution through the DLSS hooks (dlss_probe.cpp). With Ray Reconstruction wanted, the
// hook hands its evaluation here instead: a compute pass turns the base pass's G-buffer into RR's guides (diffuse and
// specular albedo, normals with roughness), and an RR feature, created in the game's own NGX context through the
// driver's _nvngx.dll exports, is evaluated on the same command list with the game's inputs. Anything missing (no
// G-buffer seen, no View matrices yet, RR not available, a failed call) leaves that frame to the game's call.
// The guides pass records plain D3D12 calls on the game's command list right before NGX's evaluation; NGX replaces the
// list's pipeline state and descriptor heaps itself, and the game restores its own after the call.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <string>

struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
struct NVSDK_NGX_Parameter;

namespace npcmotion::rr {

// The frame's view matrices, as Unreal keeps them (row major, row vectors): WorldToView with camera translation
// (GetViewMatrix()) and unjittered ViewToClipNoAA (GetProjectionNoAAMatrix()), matching NVIDIA's UE DLSS-RR plugin.
struct Matrices {
  float world_to_view[16];  // Translation(View_PreViewTranslation) * View_TranslatedWorldToView
  float view_to_clip[16];   // View_ViewToClipNoAA
  float world_time = -1;    // View_GameTime: the world's clock (s), which stands in the pause menu; negative: not known
};

// Where messages go (0 info, 1 warning, 2 error); addon.cpp passes ReShade's log.
void SetLogger(void (*log)(int level, const char* text));
// Wanted for this session (the ini's RayReconstruction, the overlay, the key).
void SetWanted(bool on);
// The selection takes effect on recreation. Auto prefers F on supported runtimes.
void SetPreset(uint32_t preset);
uint32_t PresetSetting();
bool wanted();
// Whether the game's frames should keep one size: it is on, and nothing yet says that it does not run here.
bool OneSize();
// For tests (FF7NM_TestCut, common/links.hpp): the next evaluation starts its history anew, as the first after a
// camera cut of the game's does; the view kept for the pause menu is left as it is.
void ResetHistory();
// The ini's RayReconstructionKeepView (RayTracing/docs/plan.md, "The world's light kept through the menu"):
// a camera cut keeps the view before it in a second feature, and a later cut back to its camera resumes its history
// if the world stood still meanwhile (the pause menu's close: the world as before the menu); off, or where the card has
// no room for the second (RoomForSecond), one feature, its history reset at each cut.
void SetKeepView(bool on);
// For tests: as on a card with this much video memory of its own, in MB (0: what DXGI says).
void SetCardMemory(uint64_t mb);
// The ini's RayReconstructionTransparencyGuide (RayTracing/docs/plan.md, "The hair sparkles"): the scene
// colour before the Vegetation and Hair Fix blends its soft edges over it (its FF7VH_ColorBeforeSoftEdges) given to Ray
// Reconstruction as its colour before transparency (NVIDIA's DLSS-RR Integration Guide, 3.4.11), so the surface behind
// moving soft hair keeps its history; off, none is given.
void SetTransparencyGuide(bool on);
bool transparency_guide();
// The ini's RayReconstructionSubsurfaceGuide (docs/ray-reconstruction.md, "The subsurface guide"): what the game's
// subsurface pass changed at each pixel, from FF7RebirthRayTracing (its FF7RT_SubsurfaceGuide), given to Ray
// Reconstruction as its screen-space subsurface scattering guide (NVIDIA's DLSS-RR Integration Guide, 3.4.12), so
// that the noise that pass blurs into blotches on skin is denoised; off, none is given.
void SetSubsurfaceGuide(bool on);
// The ini's RayReconstructionBlurGuide (docs/ray-reconstruction.md, "The blur guide"): what the game's depth of field
// and motion blur changed at each pixel, from FF7RebirthRayTracing (its FF7RT_BlurGuide), given to Ray Reconstruction.
void SetBlurGuide(bool on);
// The ini's RayReconstructionMotionBlurAfter (docs/ray-reconstruction.md, "The motion blur after it"): Ray
// Reconstruction gets the colour before the game's motion blur, and FF7RebirthRayTracing makes that blur of its
// picture.
void SetMotionBlurAfter(bool on);
// Development: shows one guide over DLSS's output (0 off, 1 diffuse albedo, 2 specular albedo, 3 normals, 4 roughness,
// 5 the transparencies: where the colour and the colour before transparency differ, 6 the subsurface guide, 7 the
// colour as Ray Reconstruction gets it); 0 for any other.
void SetGuideView(int guide);
int guide_view();

// The base pass's G-buffer targets A, B and C (native resources) with the formats (DXGI) of their render target views.
void OnGBuffer(ID3D12Resource* a, ID3D12Resource* b, ID3D12Resource* c, uint32_t format_a, uint32_t format_b,
               uint32_t format_c);
// A barrier's states (D3D12_RESOURCE_STATES) for a resource; the new one is kept if it is one of the G-buffer targets.
void OnBarrier(const void* resource, uint32_t old_state, uint32_t new_state);

// Development (with DlssProbe=1): each time Ray Reconstruction is switched on, the next 120 G-buffer binds and
// barriers, presents and evaluations are logged with their thread and time, to see the order the game records them in.
void SetTrace(bool on);
void TraceMarker(const char* what);

// From the DLSS hook in place of the game's evaluation: true when Ray Reconstruction ran (the game's call is then
// skipped), false to leave this frame to the game's super resolution. `pre_exposure` is the value the hook passes;
// `camera_now`, whether `matrices` are this frame's (read at a character draw of it) or an earlier one's: a camera
// cut's decision waits for the frame's own camera (g_views). `measured_frame_ms`, the time since the evaluation before.
bool Evaluate(ID3D12GraphicsCommandList* list, NVSDK_NGX_Parameter* game, float pre_exposure, const Matrices* matrices,
              bool camera_now = true, float measured_frame_ms = 0.0f);
// The game created its super resolution feature (again): Ray Reconstruction follows its sizes at the next evaluation.
void OnGameCreate();

// Tests (tests/rr_frames.cpp, where FF7RebirthRayTracing is not loaded): with `use`, the evaluations from now on are
// given `texture` (R32_FLOAT, as that add-on's FF7RT_SpecularHitDistance; nullptr: none) as the specular hit distance
// in place of the export's; without it, the export's again.
void SetTestHitDistance(bool use, ID3D12Resource* texture);

// One line for the overlay and the log.
std::string Status();
// Why it does not run, for Ray Tracing's line when its lighting stays off (FF7NM_RayReconstructionWhyNot), as a
// clause: switched off, not available (and why), or its frames left to the game's DLSS (and the last reason).
std::string WhyNot();
// Releases the RR feature, its parameters and the D3D12 objects (the add-on unloads while the game runs).
void Shutdown();

}  // namespace npcmotion::rr
