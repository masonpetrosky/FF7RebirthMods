# What several of our add-ons use, one copy each (docs/one-addon.md, step 3c): ff7r_common, a static library of
# dxcompiler.dll's use (dxc.cpp, with DXC's DXIL hash) and the game's pipeline layouts (layouts.cpp), linked by the
# parts that use them, once in the combined add-on. The root build adds this folder first; a mod's own
# CMakeLists.txt adds it when it builds alone. Its settings are its own, as the folder that adds it may set none.

# The DXIL container hash from the DirectX Shader Compiler (University of Illinois/NCSA license), without our warnings.
add_library(dxilhash STATIC ../third_party/dxc/DxilHash.cpp)
target_include_directories(dxilhash PUBLIC ../third_party/dxc)
target_compile_options(dxilhash PRIVATE /W0)

add_library(ff7r_common STATIC dxc.cpp dxc.hpp layouts.cpp layouts.hpp)
target_include_directories(ff7r_common PUBLIC .. ../third_party/reshade)
target_compile_definitions(ff7r_common PRIVATE UNICODE _UNICODE)
target_compile_options(ff7r_common PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(ff7r_common PUBLIC dxilhash)

set_target_properties(dxilhash ff7r_common PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
