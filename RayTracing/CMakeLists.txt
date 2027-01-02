cmake_minimum_required(VERSION 3.24)
project(FF7RebirthRayTracing VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")

# Our compute shaders, compiled to DXIL headers with the DirectX Shader Compiler release our add-ons ship (v1.10.2611,
# the latest; its dxil.dll next to it signs them): FF7RebirthMods' third_party/dxc/release when tools/fetch_dxc.ps1 has
# put it there (CI), else the shared copy in Documents\Tools\DXC, unless DXC_DIR names another bin\x64:
# shader(<symbol> <file> <profile> <entry> [<NAME=value> ...]) writes ${SHADER_DIR}/<symbol>.h, compiled with those
# defines. (NPC Motion's rule, which takes the Windows SDK's older dxc.)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/release/bin/x64/dxc.exe")
  set(dxc_default "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/release/bin/x64")
else()
  set(dxc_default "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/DXC/v1.10.2611/bin/x64")
endif()
# Drop a retired shared default from an existing build tree. Keep custom paths.
if(DXC_DIR MATCHES "/Tools/DXC/v[0-9.]+/bin/x64$" AND NOT EXISTS "${DXC_DIR}/dxc.exe")
  unset(DXC_DIR CACHE)
endif()
set(DXC_DIR "${dxc_default}" CACHE PATH "A DXC release's bin\\x64")
include(cmake/select_dxc.cmake)
set(SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
set(SHADER_HEADERS)
set(TEST_SHADER_HEADERS)
# Scan each shader's transitive #include "..." headers so editing one .hlsli only rebuilds shaders that include it.
function(collect_hlsl_deps start_file out_var)
  set(queue "${start_file}")
  set(visited)
  set(deps)
  while(queue)
    list(POP_FRONT queue cur)
    if(cur IN_LIST visited)
      continue()
    endif()
    list(APPEND visited "${cur}")
    if(EXISTS "${cur}")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cur}")
      file(STRINGS "${cur}" inc_lines REGEX "^[ \t]*#[ \t]*include[ \t]+\"([^\"]+)\"")
      get_filename_component(cur_dir "${cur}" DIRECTORY)
      foreach(line ${inc_lines})
        if(line MATCHES "\"([^\"]+)\"")
          set(inc_name "${CMAKE_MATCH_1}")
          if(EXISTS "${cur_dir}/${inc_name}")
            set(inc_path "${cur_dir}/${inc_name}")
          elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/${inc_name}")
            set(inc_path "${CMAKE_CURRENT_SOURCE_DIR}/src/${inc_name}")
          else()
            continue()
          endif()
          get_filename_component(inc_abs "${inc_path}" ABSOLUTE)
          list(APPEND deps "${inc_abs}")
          list(APPEND queue "${inc_abs}")
        endif()
      endforeach()
    endif()
  endwhile()
  list(REMOVE_DUPLICATES deps)
  set(${out_var} "${deps}" PARENT_SCOPE)
endfunction()

function(shader symbol file profile entry)
  set(header ${SHADER_DIR}/${symbol}.h)
  set(defines)
  foreach(define ${ARGN})
    list(APPEND defines -D ${define})
  endforeach()
  get_filename_component(src_abs "${CMAKE_CURRENT_SOURCE_DIR}/src/${file}" ABSOLUTE)
  if(FF7RT_CABIN_TRIAL AND symbol STREQUAL "kPathIndirectChar")
    if(NOT CMAKE_BINARY_DIR STREQUAL "${CMAKE_SOURCE_DIR}/build/cabin-trial")
      message(FATAL_ERROR "Cabin trials require the separate build/cabin-trial tree")
    endif()
    set(src_abs "${CMAKE_BINARY_DIR}/trial.hlsl")
  endif()
  collect_hlsl_deps("${src_abs}" shader_deps)
  add_custom_command(
    OUTPUT ${header}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
    COMMAND ${DXC_EXE} -nologo -T ${profile} -E ${entry} -O3 -HV 2021 -I ${CMAKE_CURRENT_SOURCE_DIR}/src ${defines} -Vn ${symbol} -Fh ${header} ${src_abs}
    DEPENDS ${src_abs} ${shader_deps} ${DXC_EXE} "${DXC_DIR}/dxcompiler.dll"
    VERBATIM)
  set(SHADER_HEADERS ${SHADER_HEADERS} ${header} PARENT_SCOPE)
endfunction()

# Test-only shaders: only compiled when FF7RT_TESTS=ON (skipped when building Combined / standalone add-on alone).
function(test_shader symbol file profile entry)
  set(header ${SHADER_DIR}/${symbol}.h)
  set(defines)
  foreach(define ${ARGN})
    list(APPEND defines -D ${define})
  endforeach()
  get_filename_component(src_abs "${CMAKE_CURRENT_SOURCE_DIR}/src/${file}" ABSOLUTE)
  collect_hlsl_deps("${src_abs}" shader_deps)
  add_custom_command(
    OUTPUT ${header}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
    COMMAND ${DXC_EXE} -nologo -T ${profile} -E ${entry} -O3 -HV 2021 -I ${CMAKE_CURRENT_SOURCE_DIR}/src ${defines} -Vn ${symbol} -Fh ${header} ${CMAKE_CURRENT_SOURCE_DIR}/src/${file}
    DEPENDS ${src_abs} ${shader_deps} ${DXC_EXE} "${DXC_DIR}/dxcompiler.dll"
    VERBATIM)
  set(TEST_SHADER_HEADERS ${TEST_SHADER_HEADERS} ${header} PARENT_SCOPE)
endfunction()
# The capture manager's sources (capture_manager.hpp): its bookkeeping, the environment, the characters and props, the
# scenes and the depth check.
set(CAPTURE_MANAGER_SOURCES src/capture/capture_allocation.cpp src/capture/capture_resources.cpp src/capture/capture_diagnostics.cpp
                            src/capture/capture_submission.cpp src/capture/capture_manager.cpp src/capture/capture_generations.cpp
                            src/capture/capture_rebuilds.cpp src/capture/capture_environment.cpp src/capture/capture_readback.cpp
                            src/capture/capture_fit.cpp src/capture/capture_draws.cpp src/capture/capture_draw_planning.cpp
                            src/capture/capture_meshlets.cpp
                            src/capture/capture_scene.cpp)
shader(kCaptureClearCounters capture/capture_cut.hlsl cs_6_0 ClearCounters)
shader(kWindProbe geometry/wind_probe.hlsl cs_6_0 Main)
shader(kWindStage geometry/wind_probe.hlsl cs_6_0 Stage)
shader(kWindPublish geometry/wind_probe.hlsl cs_6_0 Publish)
shader(kCaptureCut capture/capture_cut.hlsl cs_6_0 Cut)
shader(kCaptureDecodeClear capture/capture_decode.hlsl cs_6_0 ClearCounters)
shader(kCaptureSize capture/capture_decode.hlsl cs_6_0 Size)
shader(kCaptureDecode capture/capture_decode.hlsl cs_6_0 Decode)
# The offline tests' own instance and ray passes (tests/ray_passes.cpp).
test_shader(kAccelInstances ../tests/accel_instances.hlsl cs_6_0 Main)
test_shader(kFoliageTest ../tests/foliage_test.hlsl cs_6_0 Main)
test_shader(kFoliageBend ../tests/foliage_bend.hlsl cs_6_0 Main)
test_shader(kRayTest ../tests/ray_test.hlsl cs_6_5 Main)
test_shader(kRayTestCutOut ../tests/ray_test.hlsl cs_6_5 Main CUT_OUT=1)
# tests/albedo_test.cpp's primary rays (stage 4).
test_shader(kAlbedoProbe ../tests/albedo_probe.hlsl cs_6_5 Probe)
test_shader(kSrgbTable ../tests/srgb_table.hlsl cs_6_0 Main)  # the GPU's sRGB decode, for the same test
test_shader(kBc4Probe ../tests/bc4_probe.hlsl cs_6_0 Main)
# tests/gpu_crash_test.cpp's fault on purpose (build 3 (8)).
test_shader(kGpuCrashFault ../tests/gpu_crash_fault.hlsl cs_6_0 Main)
# Our passes at the game's culling, LOD, meshlet and base passes and its masked prepass (game_survey.hlsl), one set
# per pass kind.
foreach(kind Culling=1 Lod=2 Meshlet=3 Base=4 Masked=5 Albedo=6 ShadowMesh=7)
  string(REPLACE "=" ";" parts ${kind})
  list(GET parts 0 name)
  list(GET parts 1 number)
  foreach(entry Clear Mark Describe Copy Finish)
    shader(kSurvey${name}${entry} capture/game_survey.hlsl cs_6_0 ${entry} KIND=${number})
  endforeach()
endforeach()
# The base pass's decode through the game's tables (game_survey.hlsl, "Base pass only").
shader(kSurveyBaseSize capture/game_survey.hlsl cs_6_0 SizeFromGame KIND=4)
shader(kSurveyBasePlace capture/game_survey.hlsl cs_6_0 PlaceFromGame KIND=4)
shader(kSurveyBaseDecode capture/game_survey.hlsl cs_6_0 DecodeFromGame KIND=4)
shader(kSurveyBaseDecodeFinish capture/game_survey.hlsl cs_6_0 DecodeFinish KIND=4)
# The same at the environment's shadow depth mesh passes.
shader(kSurveyShadowMeshSize capture/game_survey.hlsl cs_6_0 SizeFromGame KIND=7)
shader(kSurveyShadowMeshPlace capture/game_survey.hlsl cs_6_0 PlaceFromGame KIND=7)
shader(kSurveyShadowMeshDecode capture/game_survey.hlsl cs_6_0 DecodeFromGame KIND=7)
shader(kSurveyShadowMeshDecodeFinish capture/game_survey.hlsl cs_6_0 DecodeFinish KIND=7)
# GPU crash reports separate the three kinds of read. Compile the same logic with one constant stage.
foreach(kind Base=4 ShadowMesh=7)
  string(REPLACE "=" ";" parts ${kind})
  list(GET parts 0 name)
  list(GET parts 1 number)
  shader(kSurvey${name}WindMap capture/game_survey.hlsl cs_6_0 WindMap KIND=${number})
  foreach(step Indices Positions Uvs Publish Inspect Owned)
    shader(kSurvey${name}${step} capture/game_survey.hlsl cs_6_0 DecodeFromGame KIND=${number} DECODE_STEP=k${step})
  endforeach()
endforeach()
# The masked prepass's masks (game_survey.hlsl, "Masks").
shader(kSurveyMaskedClaim capture/game_survey.hlsl cs_6_0 ClaimMasks KIND=5)
shader(kSurveyMaskedCopyMasks capture/game_survey.hlsl cs_6_0 CopyMasks KIND=5)
shader(kSurveyMaskedMasksFinish capture/game_survey.hlsl cs_6_0 MasksFinish KIND=5)
# The base pass's materials (game_survey.hlsl, "Albedo"; stage 4).
shader(kSurveyAlbedoClaim capture/game_survey.hlsl cs_6_0 ClaimAlbedo KIND=6)
shader(kSurveyAlbedoCopyAlbedo capture/game_survey.hlsl cs_6_0 CopyAlbedo KIND=6)
shader(kSurveyAlbedoFinishAlbedo capture/game_survey.hlsl cs_6_0 AlbedoFinish KIND=6)
# Stage 4, the characters and props (section_albedo.hlsl): new sections' slots cleared, the sums taken into the
# averages at each scene; the offline test's compute form of the passes' sampling.
shader(kSectionReset geometry/section_albedo.hlsl cs_6_5 Reset)
shader(kSectionFinalize geometry/section_albedo.hlsl cs_6_5 Finalize)
test_shader(kSectionSample geometry/section_albedo.hlsl cs_6_5 SampleCS)
shader(kSectionEmissive geometry/section_albedo.hlsl cs_6_5 SampleEmissiveCS EMISSIVE=1)
shader(kSectionArrival geometry/section_albedo.hlsl cs_6_5 ArrivalCS EMISSIVE_UAV=1)
shader(kSectionMeans geometry/section_albedo.hlsl cs_6_5 ArrivalMeansCS EMISSIVE_UAV=1)
shader(kSectionEmissiveUav geometry/section_albedo.hlsl cs_6_5 SampleEmissiveUavCS EMISSIVE_UAV=1)
# A scene's instances of the environment (group_instances.hlsl): what the game would draw of its groups, chosen and
# placed in the frame itself.
shader(kEnvironmentCount capture/group_instances.hlsl cs_6_0 Count COUNT=1)
shader(kEnvironmentDecide capture/group_instances.hlsl cs_6_0 Decide DECIDE=1)
shader(kEnvironmentPlace capture/group_instances.hlsl cs_6_0 Place PLACE=1)
shader(kEnvironmentWindPlace capture/group_instances.hlsl cs_6_0 Place PLACE=1 WIND_PLACE=1)
shader(kWindPose geometry/wind_pose.hlsl cs_6_0 Pose)
shader(kFoliageStage geometry/foliage_cache.hlsl cs_6_0 Stage)
shader(kFoliagePublish geometry/foliage_cache.hlsl cs_6_0 Publish)
shader(kFoliageSelect geometry/foliage_pose.hlsl cs_6_0 Select)
shader(kFoliagePose geometry/foliage_pose.hlsl cs_6_0 Pose)
shader(kEnvironmentRest capture/group_instances.hlsl cs_6_0 Rest REST=1)
shader(kSceneGather geometry/scene_gather.hlsl cs_6_0 Gather)
shader(kMeshRecords capture/mesh_records.hlsl cs_6_0 Main)
# Stage 2: the sun's visibility by ray tracing (offline form).
test_shader(kSunVisibility direct/sun_shadow.hlsl cs_6_5 Visibility)
test_shader(kShownLight ../tests/shown_light.hlsl cs_6_0 Main)
test_shader(kLightShape ../tests/light_shape.hlsl cs_6_0 Main)
test_shader(kScenerySamples ../tests/scenery_samples.hlsl cs_6_5 Main)
test_shader(kPointProposals ../tests/point_proposals.hlsl cs_6_0 Main)
test_shader(kBounceAsk ../tests/bounce_ask.hlsl cs_6_5 Main BOUNCE_CACHE=1)
test_shader(kLampDraws ../tests/lamp_draws.hlsl cs_6_5 Main)
test_shader(kRoomView ../tests/room_view.hlsl cs_6_5 Main PATH_INDIRECT_BASE=1 NO_REACH=1)
test_shader(kWaterDetailPS ../tests/water_detail.hlsl ps_6_6 Shade)
test_shader(kWaterDetailCS ../tests/water_detail.hlsl cs_6_0 Cast)
test_shader(kWaterUpdateCS ../tests/water_update.hlsl cs_6_0 Exercise)
test_shader(kSunVisibilityDetail direct/sun_shadow.hlsl cs_6_5 Visibility DETAIL=1)  # the test's diagnosis
shader(kSunVS direct/sun_shadow.hlsl vs_6_5 SunVS PIXEL=1)  # the game's form: into the light attenuation texture
shader(kSunPS direct/sun_shadow.hlsl ps_6_5 SunPS PIXEL=1)
# Stage 3: ray-traced ambient occlusion (the offline form, and the game's).
test_shader(kAoTrace direct/ao.hlsl cs_6_5 Trace)
test_shader(kAoTraceDetail direct/ao.hlsl cs_6_5 Trace DETAIL=1)  # the test's checks: surface points, characters near
shader(kAoPS direct/ao.hlsl ps_6_5 AoPS PIXEL=1)  # the game's form: into its AO texture, with kSunVS
# Ray-traced local-light shadows (offline compute form, Tier 1 LightAttenuation PS, Tier 2 additive composite PS).
test_shader(kLocalVisibility direct/local_shadow.hlsl cs_6_5 Visibility)
test_shader(kLocalVisibilityDetail direct/local_shadow.hlsl cs_6_5 Visibility DETAIL=1)  # the test's diagnosis (--detail)
test_shader(kLocalReference direct/local_shadow.hlsl cs_6_5 Reference)
test_shader(kLocalDirect direct/local_shadow.hlsl cs_6_5 DirectLight DIRECT=1)  # stage 7's direct light offline (--direct)
test_shader(kLocalSrgbTable direct/local_shadow.hlsl cs_6_5 SrgbTable DIRECT=1)  # the GPU's sRGB decode (--direct)
test_shader(kLocalDiInitial direct/local_shadow.hlsl cs_6_5 DiInitial DIRECT=1)  # stage 7's ReSTIR DI: RIS + temporal
test_shader(kLocalDiShade direct/local_shadow.hlsl cs_6_5 DiShade DIRECT=1)      # stage 7's ReSTIR DI: spatial + shade
shader(kLampPatternPS lamps/lamp_pattern.hlsl ps_6_5 CapturePattern)
shader(kLocalShadowPS direct/local_shadow.hlsl ps_6_5 LocalShadowPS PIXEL=1)
shader(kLocalCompositePS direct/local_shadow.hlsl ps_6_5 LocalCompositePS COMPOSITE=1)
# Stage 7 item 3: in-game path-traced direct light (ReSTIR DI Form B + soft-disc sun -> OutTextureColor UAV).
shader(kDirectLightPT direct/direct_light.hlsl cs_6_5 DirectLightPT)
test_shader(kDirectLightTest direct/direct_light.hlsl cs_6_5 DirectLightPT TEST_OUT=1)
shader(kDirectLightGuide direct/direct_light.hlsl cs_6_5 DirectLightGuide)
shader(kDirectLightFinish direct/direct_light.hlsl cs_6_5 DirectLightFinish)
# The offline test's stand-in for the game's sun draw (tests/fake_sun.hlsl) and unshadowed local light draw.
test_shader(kFakeSunVS ../tests/fake_sun.hlsl vs_6_0 FakeVS)
test_shader(kFakeSunPS ../tests/fake_sun.hlsl ps_6_0 FakePS)
test_shader(kFakeLocalPS ../tests/fake_local_light.hlsl ps_6_0 FakeLocalPS)
test_shader(kFakeLocalAllPS ../tests/fake_local_light.hlsl ps_6_0 FakeLocalAllPS)
shader(kDepthCheckClear direct/depth_check.hlsl cs_6_5 Clear)
shader(kDepthCheck direct/depth_check.hlsl cs_6_5 Check)
shader(kDepthCheckSample direct/depth_check.hlsl cs_6_5 Sample)
# Whether our scene fits the view, judged before our passes light it (src/geometry/scene_fit.cpp; session 38's pause menu).
shader(kSceneFit geometry/scene_fit.hlsl cs_6_5 FitView)
# Brows, lashes, stubble and fur, marked once a view for the passes that light it (src/geometry/scene_fit.cpp, RecordMarks).
shader(kBodyMarks geometry/body_marks.hlsl cs_6_5 MarkBodies)
# How far over a pixel's surface its rays start, where our scene's copy of it stands before the drawn one.
shader(kRayLift indirect/ray_lift.hlsl cs_6_5 LiftRays)
shader(kRayLiftSpread indirect/ray_lift.hlsl cs_6_5 SpreadLifts)
test_shader(kRayStart ../tests/ray_lift.hlsl cs_6_5 Main)
test_shader(kSunVisibilityMarks direct/sun_shadow.hlsl cs_6_5 Visibility MARKS=1)  # as below, with what it says
test_shader(kLocalVisibilityMarks direct/local_shadow.hlsl cs_6_5 Visibility MARKS=1)
test_shader(kAoTraceMarks direct/ao.hlsl cs_6_5 Trace MARKS=1)
# DLSS Ray Reconstruction's subsurface guide, made at the game's subsurface recombine draw (src/reconstruction/sss_guide.cpp).
shader(kSssGuide reconstruction/sss_guide.hlsl cs_6_0 Main)
# Its guide for the game's blurs before it: the colour kept before the first, the difference (src/reconstruction/blur_guide.cpp).
shader(kBlurKeep reconstruction/blur_guide.hlsl cs_6_0 Keep KEEP=1)
shader(kBlurGuide reconstruction/blur_guide.hlsl cs_6_0 Guide)
# The game's motion blur after it instead of before: what it reads kept at its draw, unpacked, drawn (src/reconstruction/motion_blur.cpp).
shader(kMotionKeep reconstruction/motion_blur.hlsl cs_6_0 Keep KEEP=1)
shader(kMotionUnpack reconstruction/motion_blur.hlsl cs_6_0 Unpack UNPACK=1)
shader(kMotionBlur reconstruction/motion_blur.hlsl cs_6_0 Blur)
shader(kReconstructedGlare reconstruction/glare.hlsl cs_6_0 Main)
test_shader(kBlurRectangle ../tests/motion_blur.hlsl vs_6_0 Main)
# Characters and props: what the game's descriptors hold, staged at a list's close; a section's geometry (skinned or
# not) and its instances.
shader(kDrawStageBones geometry/draw_geometry.hlsl cs_6_0 StageBones)
shader(kDrawStageScene geometry/draw_geometry.hlsl cs_6_0 StageScene)
shader(kDrawScenePlaces geometry/draw_geometry.hlsl cs_6_0 ScenePlaces)
shader(kDrawStageUvs geometry/draw_geometry.hlsl cs_6_0 StageUvs)
shader(kMeshletClear geometry/draw_meshlets.hlsl cs_6_0 Clear)
shader(kMeshletDecode geometry/draw_meshlets.hlsl cs_6_0 Decode)
shader(kMeshletStart geometry/draw_meshlets.hlsl cs_6_0 Start)
shader(kMeshletPlace geometry/draw_meshlets.hlsl cs_6_0 Place)
shader(kMeshletGather geometry/draw_meshlets.hlsl cs_6_0 Gather)
shader(kDrawGeometry geometry/draw_geometry.hlsl cs_6_0 Geometry SKINNED=0)
shader(kDrawCopyMask geometry/draw_geometry.hlsl cs_6_0 CopyMask)
shader(kDrawGeometrySkinned geometry/draw_geometry.hlsl cs_6_0 Geometry SKINNED=1)
shader(kDrawBatchInstances geometry/draw_geometry.hlsl cs_6_0 BatchInstances)
shader(kDrawClearCounters geometry/draw_geometry.hlsl cs_6_0 ClearCounters)
# The words our passes share (src/indirect/gi.cpp) and an offline test's (composite_test).
test_shader(kGiMarker indirect/gi.hlsl cs_6_0 Marker)
shader(kGiLevel indirect/gi.hlsl cs_6_0 Level LEVEL=1)
# The sky that the picture shows, for the light of one without a sun (src/atmosphere/shown_sky.cpp).
shader(kShownSky atmosphere/shown_sky.hlsl cs_6_0 Main)
# The game's mist round the camera, for what our mirrors show (src/atmosphere/mist.cpp).
shader(kMistFill atmosphere/mist.hlsl cs_6_0 Fill)
test_shader(kMistLook ../tests/mist.hlsl cs_6_0 Look)
# The game's shadow map of the whole level, copied round the camera (src/direct/sun_map.cpp).
shader(kSunMapFill direct/sun_map.hlsl cs_6_0 Fill)
test_shader(kSunMapLook ../tests/sun_map.hlsl cs_6_0 Look)
# Stage 5's probes (src/indirect/probes.cpp): their rays, their blend, each pixel's light from them (and its tests' form).
shader(kProbeTrace indirect/probes.hlsl cs_6_5 Trace PROBE_TRACE=1)
shader(kProbeBlend indirect/probes.hlsl cs_6_5 Blend PROBE_BLEND=1)
test_shader(kProbeBlendFp32 indirect/probes.hlsl cs_6_5 Blend PROBE_BLEND=1 FIXED_FP32=1)
shader(kProbeEye indirect/probes.hlsl cs_6_5 Eye PROBE_EYE=1)
shader(kProbeEyeSettle indirect/probes.hlsl cs_6_5 EyeSettle PROBE_EYE=1 EYE_SETTLE=1)
shader(kProbeAsked indirect/probes.hlsl cs_6_5 Asked PROBE_ASKED=1)
shader(kProbeSample indirect/probes.hlsl cs_6_5 Sample PROBE_SAMPLE=1)
test_shader(kProbeSampleAccumulate indirect/probes.hlsl cs_6_5 Sample PROBE_SAMPLE=1 ACCUMULATE=1)
test_shader(kProbeGather indirect/probes.hlsl cs_6_5 Gather PROBE_GATHER=1 ACCUMULATE=1)  # tests only: the screen probes' step 1
test_shader(kProbeGather2 indirect/probes.hlsl cs_6_5 Gather PROBE_GATHER=1 ACCUMULATE=1 GATHER_HITS=2)  # and a bounce more traced
shader(kProbePixel indirect/probes.hlsl cs_6_5 PixelLight PROBE_PIXEL=1 NO_REACH=1)  # the RR form: pass 1 (environment, 1 ray)
test_shader(kProbePixelAccumulate indirect/probes.hlsl cs_6_5 PixelLight PROBE_PIXEL=1 ACCUMULATE=1)  # the same into Out (tests)
shader(kProbePixel1 indirect/probes.hlsl cs_6_5 PixelLight PROBE_PIXEL=1 GATHER_HITS=1 NO_REACH=1)  # ... one traced hit
test_shader(kProbePixel1Accumulate indirect/probes.hlsl cs_6_5 PixelLight PROBE_PIXEL=1 GATHER_HITS=1 ACCUMULATE=1)
shader(kProbePixelBegin indirect/probes.hlsl cs_6_5 PixelBegin PROBE_PIXEL_BEGIN=1)  # zeroes compacted char/detail list
shader(kProbePixelExtra indirect/probes.hlsl cs_6_5 PixelLightExtra PROBE_PIXEL_EXTRA=1)  # pass 2 on compacted char/detail pixels
shader(kProbePixelCached indirect/probes.hlsl cs_6_5 PixelLightExtra PROBE_PIXEL_EXTRA=1 GATHER_CACHED=1)
shader(kProbePixelExtra1 indirect/probes.hlsl cs_6_5 PixelLightExtra PROBE_PIXEL_EXTRA=1 GATHER_HITS=1)  # ... one traced hit
test_shader(kProbePixelTag indirect/probes.hlsl cs_6_5 PixelLight PROBE_PIXEL=1 ACCUMULATE=1 GATHER_TAG=1)  # what each ray's light was (tests)
shader(kBounceClear indirect/probes.hlsl cs_6_5 BounceClear BOUNCE_CLEAR=1)  # the bounce cache: every slot free
shader(kBounceBegin indirect/probes.hlsl cs_6_5 BounceBegin BOUNCE_BEGIN=1)  # its list emptied
shader(kBounceList indirect/probes.hlsl cs_6_5 BounceList BOUNCE_LIST=1)  # its cells freed, taken, listed
shader(kBounceUpdate indirect/probes.hlsl cs_6_5 BounceUpdate BOUNCE_UPDATE=1)  # a ray a listed cell
shader(kBounceEmissive indirect/probes.hlsl cs_6_5 BounceInjectEmissive BOUNCE_EMISSIVE=1)  # screen-to-world emissive splat
shader(kPrimeCells indirect/probes.hlsl cs_6_5 MovingUpdate MOVING_UPDATE=1 MOVING_RAYS=8 PRIME_CELLS=1)
shader(kMovingUpdate indirect/probes.hlsl cs_6_5 MovingUpdate MOVING_UPDATE=1)  # the light on what moves
# Stage 7 item 4: Software-SER 3-pass indirect (src/indirect/path_indirect.hlsl: full-res SHaRC diffuse + compacted specular + compacted chars).
shader(kPathIndirectBase indirect/path_indirect.hlsl cs_6_5 PathIndirectBase PATH_INDIRECT_BASE=1 NO_REACH=1)
shader(kPathIndirectCut indirect/path_indirect.hlsl cs_6_5 PathIndirectBase PATH_INDIRECT_BASE=1 NO_REACH=1 CUT_SCENERY=1)
shader(kPathIndirectPairs indirect/path_indirect.hlsl cs_6_5 PathIndirectBase PATH_INDIRECT_BASE=1 NO_REACH=1 PAIRS=1)  # one ray for two pixels
shader(kPathIndirectSpec indirect/path_indirect.hlsl cs_6_5 PathIndirectSpec PATH_INDIRECT_SPEC=1 NO_REACH=1)
shader(kPrimePixels indirect/path_indirect.hlsl cs_6_5 PathIndirectChar PATH_INDIRECT_CHAR=1 GATHER_HITS=1 PRIME_PIXELS=1)
shader(kPathIndirectChar indirect/path_indirect.hlsl cs_6_5 PathIndirectChar PATH_INDIRECT_CHAR=1 GATHER_HITS=1)
shader(kPathAdded indirect/path_indirect.hlsl cs_6_5 PathAdded PATH_ADDED=1 NO_REACH=1)  # the lamps' light beside their own
# What glows in the picture, for the lamps the game has no light for (src/lamps/lamp_scan.hlsl).
shader(kLampScanClear lamps/lamp_scan.hlsl cs_6_5 Clear)
shader(kLampScanFind lamps/lamp_scan.hlsl cs_6_5 Find)
shader(kLampScanFindUav lamps/lamp_scan.hlsl cs_6_5 Find PICTURE_UAV=1)
shader(kLampScanLook lamps/lamp_scan.hlsl cs_6_5 Look)
shader(kLampScanName lamps/lamp_scan.hlsl cs_6_5 Name)
shader(kLampScanNameUav lamps/lamp_scan.hlsl cs_6_5 Name PICTURE_UAV=1)
shader(kLampScanCopies lamps/lamp_scan.hlsl cs_6_5 Copies)
shader(kLampScanMatch lamps/lamp_scan.hlsl cs_6_5 Match)
shader(kLampScanPropCopies lamps/lamp_scan.hlsl cs_6_5 PropCopies)
# Stage 6, our reflections (src/water/reflections.hlsl). The tests' own: a ray a pixel (one or two traced hits), and the
# cascades along the reflection.
test_shader(kReflectTrace water/reflections.hlsl cs_6_5 Trace REFLECT_TRACE=1 REFLECT_HITS=1 ACCUMULATE=1)
test_shader(kReflectTrace2 water/reflections.hlsl cs_6_5 Trace REFLECT_TRACE=1 REFLECT_HITS=2 ACCUMULATE=1)
test_shader(kReflectAlong water/reflections.hlsl cs_6_5 Along REFLECT_ALONG=1 ACCUMULATE=1)
# Water reflections (src/water/water_reflect.hlsl): 1 coherent ray per water pixel on probes' root signature.
shader(kWaterLearn water/water_learn.hlsl cs_6_5 LearnWater ACCUMULATE=1 NO_REACH=1)
shader(kWaterReflect water/water_reflect.hlsl cs_6_5 WaterReflect ACCUMULATE=1 NO_REACH=1)
# The game's (src/water/reflections.cpp): each pixel's rays at a rate by roughness, their sums over frames.
shader(kReflectBegin water/reflections.hlsl cs_6_5 Begin REFLECT_BEGIN=1)  # the list emptied, the frame's verdict kept
shader(kReflectClassify water/reflections.hlsl cs_6_5 Classify REFLECT_CLASSIFY=1)  # the history moved, who traces
shader(kReflectRays water/reflections.hlsl cs_6_5 ListRays REFLECT_RAYS=1)  # their rays, full waves
shader(kReflectAccumulate water/reflections.hlsl cs_6_5 Accumulate REFLECT_ACCUMULATE=1)  # the frame's rays into the history
shader(kReflectFilter water/reflections.hlsl cs_6_5 Filter REFLECT_FILTER=1)  # in motion over the neighbours, into the output
test_shader(kReflectFilterTests water/reflections.hlsl cs_6_5 Filter REFLECT_FILTER=1 ACCUMULATE=1)  # the same into Out
shader(kReflectRemember water/reflections.hlsl cs_6_5 Remember REFLECT_REMEMBER=1)  # the view kept
shader(kReflectRr water/reflections.hlsl cs_6_5 ReflectRr REFLECT_RR=1 NO_REACH=1)  # direct 2D RR-form (environment, 1 ray)
shader(kReflectShared water/reflections.hlsl cs_6_5 ReflectRr REFLECT_RR=1 SHARED_GLOSSY=1 NO_REACH=1)
shader(kReflectList water/reflections.hlsl cs_6_5 ReflectList REFLECT_RR=1 REFLECT_LIST=1 NO_REACH=1)
shader(kReflectSharedChar water/reflections.hlsl cs_6_5 ReflectRrChar REFLECT_RR_CHAR=1 SHARED_GLOSSY=1 NO_REACH=1)
shader(kReflectRrChar water/reflections.hlsl cs_6_5 ReflectRrChar REFLECT_RR_CHAR=1)  # compacted character RR reflections
shader(kReflectHold water/reflections.hlsl cs_6_5 ReflectHold REFLECT_HOLD=1)  # path tracing: moving glossy parts held
shader(kReflectRrOut water/reflections.hlsl cs_6_5 ReflectRrOut REFLECT_RR_OUT=1)  # direct RR output (SSR + hit distance)
test_shader(kReflectRrOutTests water/reflections.hlsl cs_6_5 ReflectRrOut REFLECT_RR_OUT=1 ACCUMULATE=1)  # ... tests' form
# The tests' path tracer (tests/gi_reference.hlsl).
test_shader(kGiPaths ../tests/gi_reference.hlsl cs_6_5 Paths PATHS=1)  # every bounce: the probes' reference
test_shader(kGiPathsLong ../tests/gi_reference.hlsl cs_6_5 Paths PATHS=1 PATH_HITS=16)  # past the sixth bounce
test_shader(kGiPathsOne ../tests/gi_reference.hlsl cs_6_5 Paths PATHS=1 PATH_HITS=1)  # one bounce: the probes' with it
test_shader(kGiSpecular ../tests/gi_reference.hlsl cs_6_5 Specular SPECULAR=1)  # the specular reference (stage 6)
test_shader(kGiFurnace ../tests/gi_reference.hlsl cs_6_5 Furnace FURNACE=1)  # the GGX sampling against the game's fit
test_shader(kGiFactor ../tests/gi_reference.hlsl cs_6_5 Factor FACTOR=1)  # the game's specular factor at the reference's pixels
test_shader(kGiFacing ../tests/gi_reference.hlsl cs_6_5 Facing FACING=1)  # which faces the camera sees, by DXR's flag
test_shader(kGiOurDepth ../tests/gi_reference.hlsl cs_6_5 OurDepth OUR_DEPTH=1)  # a depth our scene fits (the scene's fit)
test_shader(kGiAbove ../tests/gi_reference.hlsl cs_6_5 Above ABOVE=1)  # our environment on a grid, straight down or up

# The code our add-ons share (FF7RebirthMods' common/CMakeLists.txt): ff7r_common, dxcompiler.dll's reflection,
# disassembler and assembler with the open-source DXIL hash that signs what it assembles (common/dxc.hpp), and the
# game's pipeline layouts (common/layouts.hpp), for the add-on and the tests that recognize or patch the game's shaders.
if(NOT TARGET ff7r_common)
  add_subdirectory(../common ${CMAKE_BINARY_DIR}/common)
endif()

# The add-on's code as a part (FF7RebirthMods' docs/one-addon.md, step 3b): an object library, every object kept, for
# this add-on and the combined one; what links it gets the shared headers.
add_library(RayTracingPart OBJECT src/addon/addon.cpp src/addon/addon_diagnostics.cpp src/addon/addon_settings.cpp src/addon/capture_toggles.cpp src/addon/addon_pipelines.cpp src/addon/addon_lists.cpp
            src/addon/addon_passes_env.cpp src/addon/addon_passes_gi.cpp src/addon/addon_passes_draws.cpp src/addon/addon_passes_lights.cpp src/addon/addon_light_scene.cpp src/addon/addon_passes_local.cpp
            src/addon/addon_passes_lamps.cpp src/addon/addon_passes_guides.cpp
            src/addon/addon_overlay.cpp src/gpu/frame_capture.cpp
            src/geometry/draw_pipelines.cpp src/gpu/dxil_names.cpp src/gpu/composite_patch.cpp src/indirect/gi.cpp src/atmosphere/mist.cpp src/direct/sun_map.cpp src/indirect/probes.cpp
            src/capture/game_passes.cpp src/capture/survey.cpp src/capture/capture.cpp ${CAPTURE_MANAGER_SOURCES} src/gpu/compute.cpp src/gpu/accel.cpp
            src/geometry/draws.cpp src/direct/screen_pass.cpp src/geometry/scene_fit.cpp src/gpu/gpu_crash.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp
            src/lamps/lamp_scan.cpp src/lamps/found_lamps.cpp
            src/water/reflections.cpp src/direct/direct_light.cpp src/water/water.cpp src/water/water_patch.cpp src/reconstruction/sss_guide.cpp src/atmosphere/shown_sky.cpp
            src/reconstruction/blur_guide.cpp src/reconstruction/motion_blur.cpp src/reconstruction/glare.cpp ${SHADER_HEADERS})
target_include_directories(RayTracingPart PRIVATE src PUBLIC .. PRIVATE ${SHADER_DIR} ${CMAKE_CURRENT_BINARY_DIR}
                           PUBLIC ../third_party/reshade ../third_party/imgui)
# build_info.h: the commit the add-on is built from, for its log (cmake/build_info.cmake, run at every build).
add_custom_target(build_info
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/build_info.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_info.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/build_info.h)
add_dependencies(RayTracingPart build_info)
target_link_libraries(RayTracingPart PUBLIC d3d12 ff7r_common)

# The ReShade add-on on its own: the part and its DllMain, with a version resource for ReShade's add-on list. A module:
# a DLL only loaded, never linked against, so no import library is made for it.
configure_file(src/addon/version.rc.in version.rc @ONLY)
add_library(FF7RebirthRayTracing MODULE src/addon/dll_main.cpp ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
target_link_libraries(FF7RebirthRayTracing PRIVATE RayTracingPart)
set_target_properties(FF7RebirthRayTracing PROPERTIES SUFFIX ".addon64")
# Symbols for profiles of the installed build (FF7RebirthMods' tools/cpu_tools/cpu_symbols.py): build\FF7RebirthRayTracing.pdb.
# The code is the same as without them (/OPT:REF and /OPT:ICF, which /DEBUG would turn off, kept), and the binary names
# the PDB without its folder.
target_compile_options(RayTracingPart PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/Z7>")
target_compile_options(ff7r_common PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/Z7>")
target_compile_options(FF7RebirthRayTracing PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/Z7>")
target_link_options(FF7RebirthRayTracing PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/DEBUG;/PDBALTPATH:%_PDB%;/OPT:REF;/OPT:ICF>")

# Pure CPU tests with no GPU or capture dependencies (always available, including in the root build and CI).
# The batch's per-frame hash table against std::unordered_map (tests/flat_table_test.cpp).
add_executable(flat_table_test tests/flat_table_test.cpp)
target_include_directories(flat_table_test PRIVATE src)
add_executable(lighting_profile_test tests/lighting_profile_test.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp src/lamps/found_lamps.cpp)
target_include_directories(lighting_profile_test PRIVATE src ..)

# The sun's pass's times and spikes on given times (tests/pass_times_test.cpp).
add_executable(pass_times_test tests/pass_times_test.cpp)
target_include_directories(pass_times_test PRIVATE src)
add_executable(capture_state_test tests/capture_state_test.cpp src/capture/capture_allocation.cpp)
target_include_directories(capture_state_test PRIVATE src)

add_executable(device_startup_test tests/device_startup_test.cpp)
target_include_directories(device_startup_test PRIVATE src)
add_executable(wind_views_test tests/wind_views_test.cpp)
target_include_directories(wind_views_test PRIVATE src ..)

# The capture/GPU offline tests (tools/run_tests.sh runs them from this folder's build\): only when the ray tracing is
# built alone. In FF7RebirthMods' root build, which takes the add-on and its part for the combined add-on, NPC Motion's
# reflect_test has this one's name.
option(FF7RT_TESTS "Build the offline GPU and capture tests" ${PROJECT_IS_TOP_LEVEL})
if(NOT FF7RT_TESTS)
  return()
endif()

# Offline check of the pipeline recognition on shader containers dumped from captures (tests/reflect_test.cpp).
add_executable(reflect_test tests/reflect_test.cpp src/gpu/dxil_names.cpp)
target_include_directories(reflect_test PRIVATE src)
target_link_libraries(reflect_test PRIVATE ff7r_common)

# Offline check of the water reflection DXIL patcher (tests/water_patch_test.cpp).
add_executable(water_patch_test tests/water_patch_test.cpp src/water/water_patch.cpp src/gpu/dxil_names.cpp)
target_include_directories(water_patch_test PRIVATE src)
target_link_libraries(water_patch_test PRIVATE ff7r_common)

# The GPU crash report in every offline GPU test (tests/gpu.hpp: a lost device named with the operation it stopped at).
add_library(ff7rt_test_crash STATIC src/gpu/gpu_crash.cpp)
target_include_directories(ff7rt_test_crash PUBLIC src)

# An offline test on the GPU: its sources and the compiled shaders, our src/ and tests/ headers, Direct3D 12.
function(configure_gpu_test name)
  target_sources(${name} PRIVATE ${SHADER_HEADERS} ${TEST_SHADER_HEADERS})
  target_compile_definitions(${name} PRIVATE FF7RT_TEST_SHADERS)
  target_include_directories(${name} PRIVATE src tests ${SHADER_DIR})
  target_link_libraries(${name} PRIVATE ff7rt_test_crash d3d12 ff7r_common)
endfunction()

function(gpu_test name)
  add_executable(${name} ${ARGN})
  configure_gpu_test(${name})
endfunction()

# Feed projected hits from the compute shader through a patched translucent pixel shader.
gpu_test(water_detail_test tests/water_detail_test.cpp src/water/water_patch.cpp src/gpu/dxil_names.cpp src/gpu/compute.cpp)

# Wind in the environment mesh pass, compared with its emitted vertices by tools/rdc/verify_foliage.py.
gpu_test(foliage_test tests/foliage_test.cpp src/gpu/compute.cpp)
gpu_test(foliage_pose_test tests/foliage_pose_test.cpp src/gpu/compute.cpp)
gpu_test(foliage_refit tests/foliage_refit.cpp tests/ray_passes.cpp src/gpu/compute.cpp src/gpu/accel.cpp)
gpu_test(wind_probe_test tests/wind_probe_test.cpp src/gpu/compute.cpp)
gpu_test(wind_map_test tests/wind_map_test.cpp src/gpu/compute.cpp)
gpu_test(wind_pose_test tests/wind_pose_test.cpp src/gpu/compute.cpp src/gpu/accel.cpp)

# Stage 5's way into the game's ambient composite (tests/composite_test.cpp): Kalm's composite 14568 run offline from
# its dumped inputs (tests/dispatch_harness.hpp, tools/export_dispatch_reference.py).
gpu_test(composite_test tests/composite_test.cpp src/gpu/composite_patch.cpp src/gpu/dxil_names.cpp src/indirect/gi.cpp src/atmosphere/mist.cpp src/gpu/compute.cpp)

# The game's shadow map of the whole level on the buffers its own pass had, and on made-up ones (tests/sun_map_test.cpp).
gpu_test(sun_map_test tests/sun_map_test.cpp src/direct/sun_map.cpp src/gpu/compute.cpp)

# The game's mist as our rays find it, against the game's own sum of it along its view (tests/mist_test.cpp).
gpu_test(mist_test tests/mist_test.cpp src/atmosphere/mist.cpp src/gpu/compute.cpp)

# The GPU crash report (build 3 (8)). The default checks markers. Two manual modes reset GPU work.
gpu_test(gpu_crash_test tests/gpu_crash_test.cpp src/gpu/gpu_crash.cpp src/gpu/compute.cpp)
target_link_libraries(gpu_crash_test PRIVATE dxgi)

# Offline check of the environment capture's cut on real game data (tests/cut_test.cpp, the folder from
# tools/export_cut_reference.py).
gpu_test(cut_test tests/cut_test.cpp src/capture/capture.cpp src/gpu/compute.cpp)

# Offline check of the environment capture's decode on real game data and on corrupted data (tests/decode_test.cpp,
# the folder from tools/export_decode_reference.py).
gpu_test(decode_test tests/decode_test.cpp src/capture/capture.cpp src/gpu/compute.cpp)

# Offline check of the acceleration structures over the capture: one dispatch's BLASes, instances and TLAS, rays
# against two CPU references (tests/rt_test.cpp, the folder from tools/export_rt_reference.py).
gpu_test(rt_test tests/rt_test.cpp tests/ray_passes.cpp src/capture/capture.cpp src/gpu/accel.cpp src/gpu/compute.cpp)

# Offline check of which pipelines are the game's culling, LOD, meshlet and base passes (tests/pass_test.cpp).
add_executable(pass_test tests/pass_test.cpp src/capture/game_passes.cpp)
target_include_directories(pass_test PRIVATE src)
target_link_libraries(pass_test PRIVATE ff7r_common)

# Offline check of stage 5's lamps on the CPU (tests/lamps_test.cpp): the game's light draws recognized and read as
# RenderDoc reads them, the kept list's rules (the folders from tools/rdc_lights.py).
add_executable(lamps_test tests/lamps_test.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp src/capture/game_passes.cpp
                          src/gpu/dxil_names.cpp)
target_include_directories(lamps_test PRIVATE src)
target_link_libraries(lamps_test PRIVATE ff7r_common)

# Not a check: a session's lamps (LampLog=3) played back through the kept list (tests/lamps_replay.cpp).
add_executable(lamps_replay tests/lamps_replay.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp)
target_include_directories(lamps_replay PRIVATE src)

# Offline check of the View members our code reads (src/gpu/view_layout.h) in the game's shaders (tests/view_layout_test.cpp).
add_executable(view_layout_test tests/view_layout_test.cpp src/gpu/dxil_names.cpp src/capture/game_passes.cpp)
target_include_directories(view_layout_test PRIVATE src)
target_link_libraries(view_layout_test PRIVATE ff7r_common)

# Offline check of the add-on's recognition of the game's character and prop draw pipelines on the captures' own
# shaders and input layouts (tests/draw_pipelines_test.cpp, the folders from tools/rdc_draw_pipelines.py).
add_executable(draw_pipelines_test tests/draw_pipelines_test.cpp src/geometry/draw_pipelines.cpp src/gpu/dxil_names.cpp
               src/capture/game_passes.cpp)
target_include_directories(draw_pipelines_test PRIVATE src ../third_party/reshade)
target_link_libraries(draw_pipelines_test PRIVATE ff7r_common)

# Offline check of our passes at the game's environment passes on fake game tables built from the Kalm capture's
# buffers (tests/survey_test.cpp), with GPU-based validation: referenced groups, fingerprints, sizes and copies.
gpu_test(survey_test tests/survey_test.cpp src/capture/survey.cpp src/capture/game_passes.cpp src/gpu/compute.cpp)

# Re-submit a lighting table after its source heap and CPU descriptors are gone.
add_executable(leaf_views_test tests/leaf_views_test.cpp)
target_include_directories(leaf_views_test PRIVATE src)
target_link_libraries(leaf_views_test PRIVATE d3d12 dxgi d3dcompiler)

# Offline check of the masks on the Kalm capture's masked prepass dispatch 4564 and its masks (tests/masks_test.cpp):
# the claims its batch makes and every mask's bits against the BC4 data decoded in Python.
gpu_test(masks_test tests/masks_test.cpp src/capture/survey.cpp src/capture/game_passes.cpp src/gpu/compute.cpp)

# Offline check of the character and prop passes on Kalm's base pass draws (tests/draws_test.cpp).
gpu_test(draws_test tests/draws_test.cpp tests/ray_passes.cpp src/geometry/draws.cpp src/gpu/accel.cpp src/gpu/compute.cpp)

# The tests of the whole capture, over simulated frames (tests/fake_frames.hpp), build on all of it.
# Compile the common implementation once with the test shader definitions.
add_library(ff7rt_test_capture OBJECT ${CAPTURE_MANAGER_SOURCES} src/capture/capture.cpp src/capture/survey.cpp src/capture/game_passes.cpp
    src/gpu/compute.cpp src/gpu/accel.cpp src/geometry/draws.cpp src/geometry/scene_fit.cpp)

configure_gpu_test(ff7rt_test_capture)
set(MANAGER_TEST_OBJECTS $<TARGET_OBJECTS:ff7rt_test_capture>)

# Opaque LocalVF prepass through the same batching, instance placement and TLAS as the game. No dumps needed.
gpu_test(meshlet_props_test tests/meshlet_props_test.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of the props' cut-outs on two frames of Costa del Sol (tests/prop_masks_test.cpp): the UVs their vertex
# shaders fetch, and through the capture their holes for our rays.
gpu_test(prop_masks_test tests/prop_masks_test.cpp tests/ray_passes.cpp ${MANAGER_TEST_OBJECTS})
target_link_libraries(prop_masks_test PRIVATE dxgi)

# Offline check of the fur that a second texture cuts out (tests/strands_test.cpp): Red XIII's and Cait Sith's, and
# Vincent's cloak of the same material, through the capture, ray by ray against the game's textures.
gpu_test(strands_test tests/strands_test.cpp tests/ray_passes.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of the capture manager over simulated frames on fake game tables (tests/manager_test.cpp): surveys,
# copies, cuts and readbacks through its own fences, against the game's views and the Python cut.
gpu_test(manager_test tests/manager_test.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of what a scene holds of the environment against the CPU's own choice by the game's size test
# (tests/environment_test.cpp), on a frame's whole view.
gpu_test(environment_test tests/environment_test.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of the environment's acceleration structures copied into the room they take (tests/compact_test.cpp):
# every ray meets in them what it met in the ones they are copies of.
gpu_test(compact_test tests/compact_test.cpp tests/ray_passes.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of the masked surfaces end to end on the Kalm frame's masked group (tests/masked_scene_test.cpp): its
# masks captured at its masked prepass, and the check against the frame's depth with and without them.
gpu_test(masked_scene_test tests/masked_scene_test.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of build 50 on The Hold's bar capture 8760 (tests/keep_test.cpp): a group out of view, its global slot
# given to another group, stays in our scene (and goes when memory runs short or after keep_unseen_frames).
gpu_test(keep_test tests/keep_test.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of a group whose prefabs have no LOD hierarchy, built without the LOD pass (tests/flat_group_test.cpp,
# session 31): the cruise ship's group from capture 7739, copied, cut flat, decoded and given its BLASes.
gpu_test(flat_group_test tests/flat_group_test.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of a group no base pass draws, decoded at a shadow mesh pass (tests/shadow_group_test.cpp): Kalm's
# group 77104 at its shadow pass 9787, with and without the texture coordinates.
gpu_test(shadow_group_test tests/shadow_group_test.cpp ${MANAGER_TEST_OBJECTS})

# Offline check of the sun's visibility by ray tracing on the Kalm frame against the game's shadows
# (tests/sun_shadow_test.cpp): no false shadows where we find an occluder, no acne where the game is lit.
gpu_test(sun_shadow_test tests/sun_shadow_test.cpp ${MANAGER_TEST_OBJECTS} src/direct/screen_pass.cpp)

# Offline check of ray-traced local-light shadows on frame 9367 (The Hold, tests/local_shadow_test.cpp): Tier 1
# shadowed local lights, soft area-light RR sampling, and Tier 2 unshadowed local-light compositing.
gpu_test(local_shadow_test tests/local_shadow_test.cpp ${MANAGER_TEST_OBJECTS} src/direct/screen_pass.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp)
# Stage 7's direct light (build 66), ReSTIR DI (build 67) and in-game direct_light pass (item 3) on frame 9367.
gpu_test(direct_light_test tests/direct_light_test.cpp ${MANAGER_TEST_OBJECTS} src/direct/screen_pass.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp
         src/direct/direct_light.cpp)

# Offline check of the ray-traced AO on the Kalm frame against a reference of many rays and the game's AO
# (tests/ao_test.cpp, stage 3): convergence, the masked materials' holes, halos, contact, the pass in game form.
gpu_test(ao_test tests/ao_test.cpp ${MANAGER_TEST_OBJECTS} src/direct/screen_pass.cpp)

# Offline check of the materials at hit points on the Kalm frame (tests/albedo_test.cpp, stage 4): the base pass's
# materials captured into tiles, each tile against its textures, and our albedo at primary rays' hits against the
# G-buffer's.
gpu_test(albedo_test tests/albedo_test.cpp ${MANAGER_TEST_OBJECTS} src/direct/screen_pass.cpp)

gpu_test(probes_test tests/probes_test.cpp tests/probes_lamps_test.cpp tests/probes_rr_test.cpp
         tests/probes_pixel_test.cpp tests/probes_player_test.cpp tests/probes_player_direct_test.cpp
         tests/probes_player_cuts_test.cpp tests/probes_player_arms_test.cpp tests/probes_view_test.cpp
         tests/probes_pt_reference_test.cpp
         ${MANAGER_TEST_OBJECTS} src/gpu/composite_patch.cpp src/gpu/dxil_names.cpp
         src/indirect/gi.cpp src/atmosphere/mist.cpp src/indirect/probes.cpp src/direct/screen_pass.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp src/water/reflections.cpp
         src/direct/direct_light.cpp)

# Offline GPU check of the native swapchain A/B frame capturer (tests/frame_capture_test.cpp).
gpu_test(frame_capture_test tests/frame_capture_test.cpp tests/recorder_failures.cpp tests/submission_failures.cpp src/gpu/frame_capture.cpp ${MANAGER_TEST_OBJECTS})

# Offline GPU check of the fit judgement seeing as the game's rasterizer sees, on a scene made in the test
# (tests/fit_seen_test.cpp: the camera inside a mesh's shell).
gpu_test(fit_seen_test tests/fit_seen_test.cpp src/geometry/draws.cpp src/atmosphere/shown_sky.cpp src/geometry/scene_fit.cpp src/gpu/accel.cpp src/gpu/compute.cpp src/direct/screen_pass.cpp
         src/indirect/gi.cpp src/atmosphere/mist.cpp src/indirect/probes.cpp src/water/reflections.cpp src/direct/direct_light.cpp src/lamps/lamps.cpp src/lamps/lamp_lift.cpp
         src/lamps/lamp_scan.cpp src/lamps/found_lamps.cpp)

# Offline GPU check of Ray Reconstruction's subsurface guide on capture 8760's subsurface recombine draw
# (tests/sss_guide_test.cpp).
gpu_test(sss_guide_test tests/sss_guide_test.cpp src/reconstruction/sss_guide.cpp src/gpu/compute.cpp)

# Offline GPU check of its guide for the game's blurs, on a picture made in the test (tests/blur_guide_test.cpp).
gpu_test(blur_guide_test tests/blur_guide_test.cpp src/reconstruction/blur_guide.cpp src/gpu/compute.cpp)
# And of the game's motion blur made after it (tests/motion_blur_test.cpp).
gpu_test(motion_blur_test tests/motion_blur_test.cpp src/reconstruction/motion_blur.cpp src/reconstruction/glare.cpp src/gpu/compute.cpp)

# No test: holds video memory beside the game, so that it runs as on a smaller card (tests/vram_hog.cpp).
add_executable(vram_hog tests/vram_hog.cpp)
target_link_libraries(vram_hog PRIVATE d3d12 dxgi)

# Fast offline DLSS-RR quantitative & visual verifier (Vanilla vs Hybrid vs PathTraced 4K R11G11B10 sequences).
add_executable(rr_verify tests/rr_verify.cpp)
