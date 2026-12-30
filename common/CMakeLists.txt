# What several of our add-ons use, one copy each (docs/one-addon.md, step 3c): ff7r_common, a static library of
# dxcompiler.dll's use (dxc.cpp, with DXC's DXIL hash) and the game's pipeline layouts (layouts.cpp), linked by the
# parts that use them, once in the combined add-on. The root build adds this folder first; a mod's own
# CMakeLists.txt adds it when it builds alone. Its settings are its own, as the folder that adds it may set none.

# The DXIL container hash from the DirectX Shader Compiler (University of Illinois/NCSA license), without our warnings.
add_library(dxilhash STATIC ../third_party/dxc/DxilHash.cpp)
target_include_directories(dxilhash PUBLIC ../third_party/dxc)
target_compile_options(dxilhash PRIVATE /W0)

add_library(ff7r_common STATIC dxc.cpp dxc.hpp layouts.cpp layouts.hpp pipeline_recipe.cpp pipeline_recipe.hpp crc32.hpp)
target_include_directories(ff7r_common PUBLIC .. ../third_party/reshade)
target_compile_definitions(ff7r_common PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(ff7r_common PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(ff7r_common PUBLIC dxilhash)

# The background queue on its own (background.hpp: the parts' log lines; tools/check_fast.ps1 runs the test).
add_executable(background_test tests/background_test.cpp background.hpp)
target_include_directories(background_test PRIVATE ..)
target_compile_options(background_test PRIVATE /W4 /permissive- /utf-8)

add_executable(ini_float_test tests/ini_float_test.cpp)
target_include_directories(ini_float_test PRIVATE ..)
target_compile_options(ini_float_test PRIVATE /W4 /permissive- /utf-8)

# A game that crashes while it closes ends by itself (closing_fault.hpp).
add_executable(closing_fault_test tests/closing_fault_test.cpp closing_fault.hpp)
target_include_directories(closing_fault_test PRIVATE ..)
target_compile_options(closing_fault_test PRIVATE /W4 /permissive- /utf-8)

# Pipeline copies must still be valid after the callback returns and the worker runs.
add_executable(pipeline_recipe_test tests/pipeline_recipe_test.cpp)
target_link_libraries(pipeline_recipe_test PRIVATE ff7r_common)
target_compile_options(pipeline_recipe_test PRIVATE /W4 /permissive- /utf-8)

# What a thread keeps of the game's objects and maps (recent.hpp); --time: a bind's lookup, asked and kept.
add_executable(recent_test tests/recent_test.cpp recent.hpp)
target_include_directories(recent_test PRIVATE ..)
target_compile_options(recent_test PRIVATE /W4 /permissive- /utf-8)

# A method of a COM class with ours in its place, and its own again (method_hook.hpp).
add_executable(method_hook_test tests/method_hook_test.cpp method_hook.hpp game_code.hpp)
add_library(method_hook_fixture MODULE tests/method_hook_fixture.cpp method_hook.hpp game_code.hpp)
target_include_directories(method_hook_fixture PRIVATE ..)
target_compile_options(method_hook_fixture PRIVATE /W4 /permissive- /utf-8)
add_dependencies(method_hook_test method_hook_fixture)
target_include_directories(method_hook_test PRIVATE ..)
target_compile_options(method_hook_test PRIVATE /W4 /permissive- /utf-8)

# What a shader container answered, remembered (dxc.cpp); tools/check_fast.ps1 runs the test, on the game's shader
# containers too where RayTracing's captures are.
add_executable(shader_memory_test tests/shader_memory_test.cpp)
target_link_libraries(shader_memory_test PRIVATE ff7r_common)
target_compile_options(shader_memory_test PRIVATE /W4 /permissive- /utf-8)

set_target_properties(dxilhash ff7r_common background_test closing_fault_test pipeline_recipe_test recent_test method_hook_test method_hook_fixture shader_memory_test PROPERTIES
                      CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
