cmake_minimum_required(VERSION 3.24)
project(FF7RebirthModsCombined VERSION 0.3.0 LANGUAGES CXX)

# The combined add-on (docs/one-addon.md, step 4): FF7RebirthMods.addon64, every part in one file. In the root
# build the parts come from their folders' builds; built alone (cmake -S Combined) it adds those folders itself.
foreach(mod Anisotropic FrameLimit NpcMotion RayTracing StreamingFix VegetationAndHairFix)
  if(NOT TARGET ${mod}Part)
    add_subdirectory(../${mod} ${CMAKE_BINARY_DIR}/${mod})
  endif()
  target_compile_options(${mod}Part PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/Z7>")  # (symbols, below)
endforeach()

configure_file(src/version.rc.in version.rc @ONLY)
add_library(FF7RebirthMods MODULE src/dll_main.cpp ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
target_link_libraries(FF7RebirthMods PRIVATE AnisotropicPart FrameLimitPart NpcMotionPart RayTracingPart
                      StreamingFixPart VegetationAndHairFixPart)
set_target_properties(FF7RebirthMods PROPERTIES SUFFIX ".addon64" CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_compile_definitions(FF7RebirthMods PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(FF7RebirthMods PRIVATE /W4 /permissive- /utf-8)
# Symbols for profiles of the installed build (tools/cpu_symbols.py), as Ray Tracing's: build\Combined\FF7RebirthMods.pdb.
# The code is the same as without them (/OPT:REF and /OPT:ICF, which /DEBUG would turn off, kept), and the binary names
# the PDB without its folder.
target_compile_options(FF7RebirthMods PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/Z7>")
target_link_options(FF7RebirthMods PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/DEBUG;/PDBALTPATH:%_PDB%;/OPT:REF;/OPT:ICF>")
