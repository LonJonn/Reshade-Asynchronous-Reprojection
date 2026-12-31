# Out-of-process presenter (dynamic CRT to match NVIDIA's nvsdk_ngx_d.lib).
add_library(fw_presenter_core STATIC render/renderer.cpp render/fill_behind.cpp render/edge_fill.cpp render/object_motion.cpp render/picture_watch.cpp render/world_marks.cpp latewarp/latewarp12.cpp render/output_effects.cpp)
target_link_libraries(fw_presenter_core PUBLIC fw_options d3d12 dxgi dcomp d3dcompiler
                      "${FW_NGX_LIB}" advapi32 bcrypt version shlwapi shell32 ole32)
target_include_directories(fw_presenter_core SYSTEM PUBLIC "${FW_NGX_INCLUDE}")
target_include_directories(fw_presenter_core SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/third_party/reshade/include)  # (output_effects.cpp: ReShade loaded as a library)
target_precompile_headers(fw_presenter_core PRIVATE <windows.h> <d3d12.h> <dxgi1_6.h> <wrl/client.h>
                          <algorithm> <atomic> <cmath> <cstdint> <cstdio> <cstring> <memory> <string> <vector>)
set_target_properties(fw_presenter_core PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

# The presenter's shaders compiled at build time and built into it (FW_SHADERS - see Renderer::bake_shaders): a game's
# first start compiles nothing. shader_bake keeps its own cache, so only changed shaders are compiled again.
add_executable(shader_bake render/shader_bake.cpp)
target_link_libraries(shader_bake PRIVATE fw_presenter_core)
set_target_properties(shader_bake PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
set(FW_SHADER_PACK "${CMAKE_BINARY_DIR}/shaders.pack")
add_custom_command(OUTPUT "${FW_SHADER_PACK}"
                   COMMAND shader_bake "${FW_SHADER_PACK}" "${CMAKE_BINARY_DIR}/shader_bake_cache"
                   DEPENDS shader_bake render/renderer.cpp render/fill_behind.cpp render/edge_fill.cpp render/object_motion.cpp render/picture_watch.cpp render/world_marks.cpp render/shaders.hpp
                   COMMENT "Compiling the presenter's shaders into shaders.pack")
file(WRITE "${CMAKE_BINARY_DIR}/shaders.rc" "FW_SHADERS RCDATA \"${FW_SHADER_PACK}\"\n")
set_source_files_properties("${CMAKE_BINARY_DIR}/shaders.rc" PROPERTIES OBJECT_DEPENDS "${FW_SHADER_PACK}")
add_custom_target(shader_pack DEPENDS "${FW_SHADER_PACK}")  # (one target: two would run the bake at once on the same file)

add_executable(LARRPresenter WIN32 app/main.cpp
               app/intake.cpp
               pacing/pacing.cpp
               app/predict_step.cpp
               app/lead_step.cpp
               app/status_log.cpp
               app/capture_keys.cpp
               latewarp/latewarp_session.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
target_link_libraries(LARRPresenter PRIVATE fw_presenter_core user32 pdh xinput cabinet)
add_dependencies(LARRPresenter shader_pack)
set_target_properties(LARRPresenter PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
                      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/LARR")
# Every build ends by checking the presenter it leaves is the one the sources make (a fresh exe, freshly baked
# shaders built into it) - see cmake/verify_presenter.cmake. Runs on every build, also when nothing was rebuilt.
add_custom_target(verify_presenter ALL
                  COMMAND ${CMAKE_COMMAND} -DPACK=${FW_SHADER_PACK} -DEXE=$<TARGET_FILE:LARRPresenter>
                          -DSRC=${CMAKE_CURRENT_SOURCE_DIR}
                          -P ${CMAKE_SOURCE_DIR}/cmake/verify_presenter.cmake
                  COMMENT "Checking the presenter is fresh and carries the current shaders")
add_dependencies(verify_presenter LARRPresenter)
if(EXISTS "${LATEWARP_DLL}")
  add_custom_command(TARGET LARRPresenter POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different "${LATEWARP_DLL}" "$<TARGET_FILE_DIR:LARRPresenter>")
endif()
