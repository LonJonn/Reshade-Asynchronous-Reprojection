# In-game ReShade add-on (static CRT so it has no runtime dependency inside the game).
add_library(LARRAddon SHARED
  addon.cpp
  panel/panel.cpp
  panel/lab.cpp
  transport/producer.cpp
  transport/vk_transport.cpp
  upscalers/streamline_hooks.cpp
  upscalers/ngx_hooks.cpp
  upscalers/ffx_hooks.cpp
  feed/reshade_feed.cpp
  effects/output_effects.cpp
  feed/depth_choice.cpp
  diagnostics/ui_probe.cpp
  feed/mv_probe.cpp
  camera/camera_search.cpp
  camera/direct_camera.cpp
  hud/ui_layer.cpp
  upscalers/shader_scan.cpp
  hud/hud_learn.cpp
  adapters/unreal5/game_probe.cpp
  pacing/frame_cap.cpp
  diagnostics/fault_log.cpp
  adapters/host.cpp
  adapters/creation/creation.cpp
  adapters/creation/creation_view.cpp
  adapters/creation/fallout4.cpp
  adapters/unreal5/stalker2.cpp
  adapters/unreal5/unreal5_view.cpp
  adapters/toolkit/first_person.cpp
  adapters/toolkit/mouse_observer.cpp
  adapters/xray/xray.cpp
  adapters/xray/xray_input.cpp
  adapters/xray/xray_view.cpp
  camera/input_feed.cpp
  camera/mouse_lead.cpp
  viewmodel/viewmodel_cover.cpp
  diagnostics/constants_probe.cpp
  viewmodel/viewmodel_cover12.cpp
  diagnostics/fp_capture.cpp
  diagnostics/fp_probe.cpp
  diagnostics/game_cost.cpp
  support/inline_hook.cpp)
# (which build this is, in the panel beside the version)
add_custom_target(build_id COMMAND ${CMAKE_COMMAND} "-DSOURCE=${PROJECT_SOURCE_DIR}" "-DHEADER=${CMAKE_BINARY_DIR}/generated/build_id.hpp"
                  -P "${PROJECT_SOURCE_DIR}/cmake/build_id.cmake" BYPRODUCTS "${CMAKE_BINARY_DIR}/generated/build_id.hpp" COMMENT "")
add_dependencies(LARRAddon build_id)
target_include_directories(LARRAddon PRIVATE "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(LARRAddon PRIVATE fw_options d3d12 dxgi d3dcompiler ole32 oleaut32 advapi32)
# Symbols (LARR.pdb, kept in the build folder): the fault log's offsets resolve to functions and lines (fault_log.cpp)
target_compile_options(LARRAddon PRIVATE /Zi)
target_link_options(LARRAddon PRIVATE /DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:%_PDB%)  # (the file name alone in the add-on, not the path it was built in)
# NGX headers only (no library); Khronos Vulkan headers for Vulkan games.
target_include_directories(LARRAddon SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/third_party/reshade/include ${PROJECT_SOURCE_DIR}/third_party/imgui ${PROJECT_SOURCE_DIR}/third_party/vulkan/include "${FW_NGX_INCLUDE}")
target_precompile_headers(LARRAddon PRIVATE <windows.h> <d3d11.h> <d3d12.h> <dxgi1_6.h> <wrl/client.h>
                          <algorithm> <atomic> <cmath> <cstdint> <cstdio> <cstring> <memory> <mutex> <string> <unordered_map> <vector>)
set_target_properties(LARRAddon PROPERTIES OUTPUT_NAME "LARR" PREFIX "" SUFFIX ".addon64"
                      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
