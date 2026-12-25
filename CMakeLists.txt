cmake_minimum_required(VERSION 3.24)
project(FrameWarp VERSION 2.5.0 LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "FrameWarp requires Windows, MSVC and x64.")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LATEWARP_DLL "${CMAKE_CURRENT_SOURCE_DIR}/third_party/latewarp/nvngx_latewarp.dll" CACHE FILEPATH
    "NVIDIA Reflex 2 Frame Warp DLL (not redistributable; copied next to the presenter)")

# NVIDIA NGX SDK (not included): a checkout of https://github.com/NVIDIA/DLSS, or a folder holding its
# headers and nvsdk_ngx_d.lib side by side.
set(FW_NGX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/DLSS" CACHE PATH "NVIDIA DLSS SDK checkout (github.com/NVIDIA/DLSS)")
if(NOT EXISTS "${FW_NGX_DIR}/include/nvsdk_ngx.h" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ngx/nvsdk_ngx.h")
  set(FW_NGX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ngx")
endif()
find_path(FW_NGX_INCLUDE nvsdk_ngx.h PATHS "${FW_NGX_DIR}/include" "${FW_NGX_DIR}" NO_DEFAULT_PATH NO_CACHE)
find_file(FW_NGX_LIB nvsdk_ngx_d.lib PATHS "${FW_NGX_DIR}/lib/Windows_x86_64/x64" "${FW_NGX_DIR}" NO_DEFAULT_PATH NO_CACHE)
if(NOT FW_NGX_INCLUDE OR NOT FW_NGX_LIB)
  message(FATAL_ERROR "NVIDIA NGX SDK not found. Run\n  git clone --depth 1 https://github.com/NVIDIA/DLSS third_party/DLSS\n"
                      "or pass -DFW_NGX_DIR=<path to a DLSS SDK checkout>.")
endif()

add_library(fw_options INTERFACE)
target_compile_options(fw_options INTERFACE /W4 /permissive- /EHsc /utf-8 /MP)
target_compile_definitions(fw_options INTERFACE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE FW_VERSION="${PROJECT_VERSION}")
target_include_directories(fw_options INTERFACE src)

# In-game ReShade add-on (static CRT so it has no runtime dependency inside the game).
add_library(FrameWarpAddon SHARED src/addon/addon.cpp src/addon/panel.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/streamline_hooks.cpp
            src/addon/ngx_hooks.cpp src/addon/ffx_hooks.cpp src/addon/reshade_feed.cpp src/addon/output_effects.cpp src/addon/depth_choice.cpp src/addon/ui_probe.cpp src/addon/mv_probe.cpp src/addon/camera_search.cpp src/addon/direct_camera.cpp src/addon/ui_layer.cpp src/addon/shader_scan.cpp src/addon/hud_learn.cpp src/addon/game_probe.cpp src/addon/frame_cap.cpp src/addon/fault_log.cpp src/addon/adapters/host.cpp src/addon/adapters/stalker2.cpp src/addon/adapters/unreal5_view.cpp src/addon/adapters/toolkit/first_person.cpp src/addon/adapters/toolkit/mouse_observer.cpp src/addon/adapters/xray.cpp src/addon/adapters/xray_input.cpp src/addon/adapters/xray_view.cpp src/addon/input_feed.cpp src/addon/viewmodel_cover.cpp src/addon/viewmodel_cover12.cpp src/addon/fp_capture.cpp src/addon/fp_probe.cpp src/addon/game_cost.cpp src/common/inline_hook.cpp)
target_link_libraries(FrameWarpAddon PRIVATE fw_options d3d12 dxgi d3dcompiler ole32 oleaut32 advapi32)
# Symbols (FrameWarp.pdb, kept in the build folder): the fault log's offsets resolve to functions and lines (fault_log.cpp)
target_compile_options(FrameWarpAddon PRIVATE /Zi)
target_link_options(FrameWarpAddon PRIVATE /DEBUG /OPT:REF /OPT:ICF)
# NGX headers only (no library); Khronos Vulkan headers for Vulkan games.
target_include_directories(FrameWarpAddon SYSTEM PRIVATE third_party/reshade/include third_party/imgui third_party/vulkan/include "${FW_NGX_INCLUDE}")
set_target_properties(FrameWarpAddon PROPERTIES OUTPUT_NAME "FrameWarp" PREFIX "" SUFFIX ".addon64"
                      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Development: a repeatable in-game measurement - scripted camera turns while XPAR's configuration is switched (E027).
add_executable(fw_bench src/bench/fw_bench.cpp)
target_link_libraries(fw_bench PRIVATE fw_options pdh winmm)

# Out-of-process presenter (dynamic CRT to match NVIDIA's nvsdk_ngx_d.lib).
add_library(fw_presenter_core STATIC src/presenter/renderer.cpp src/presenter/fill_behind.cpp src/presenter/object_motion.cpp src/presenter/latewarp12.cpp src/presenter/output_effects.cpp)
target_link_libraries(fw_presenter_core PUBLIC fw_options d3d12 dxgi dcomp d3dcompiler
                      "${FW_NGX_LIB}" advapi32 bcrypt version shlwapi shell32 ole32)
target_include_directories(fw_presenter_core SYSTEM PUBLIC "${FW_NGX_INCLUDE}")
target_include_directories(fw_presenter_core SYSTEM PRIVATE third_party/reshade/include)  # (output_effects.cpp: ReShade loaded as a library)
set_target_properties(fw_presenter_core PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

# The presenter's shaders compiled at build time and built into it (FW_SHADERS - see Renderer::bake_shaders): a game's
# first start compiles nothing. shader_bake keeps its own cache, so only changed shaders are compiled again.
add_executable(shader_bake src/presenter/shader_bake.cpp)
target_link_libraries(shader_bake PRIVATE fw_presenter_core)
set_target_properties(shader_bake PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
set(FW_SHADER_PACK "${CMAKE_BINARY_DIR}/shaders.pack")
add_custom_command(OUTPUT "${FW_SHADER_PACK}"
                   COMMAND shader_bake "${FW_SHADER_PACK}" "${CMAKE_BINARY_DIR}/shader_bake_cache"
                   DEPENDS shader_bake src/presenter/renderer.cpp src/presenter/fill_behind.cpp src/presenter/object_motion.cpp src/presenter/shaders.hpp
                   COMMENT "Compiling the presenter's shaders into shaders.pack")
file(WRITE "${CMAKE_BINARY_DIR}/shaders.rc" "FW_SHADERS RCDATA \"${FW_SHADER_PACK}\"\n")
set_source_files_properties("${CMAKE_BINARY_DIR}/shaders.rc" PROPERTIES OBJECT_DEPENDS "${FW_SHADER_PACK}")
add_custom_target(shader_pack DEPENDS "${FW_SHADER_PACK}")  # (one target: two would run the bake at once on the same file)

add_executable(FrameWarpPresenter WIN32 src/presenter/main.cpp
               src/presenter/intake.cpp
               src/presenter/pacing.cpp
               src/presenter/predict_step.cpp
               src/presenter/status_log.cpp
               src/presenter/capture_keys.cpp
               src/presenter/latewarp_session.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
target_link_libraries(FrameWarpPresenter PRIVATE fw_presenter_core user32 pdh xinput cabinet)
add_dependencies(FrameWarpPresenter shader_pack)
set_target_properties(FrameWarpPresenter PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
                      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/FrameWarp")
# Every build ends by checking the presenter it leaves is the one the sources make (a fresh exe, freshly baked
# shaders built into it) - see cmake/verify_presenter.cmake. Runs on every build, also when nothing was rebuilt.
add_custom_target(verify_presenter ALL
                  COMMAND ${CMAKE_COMMAND} -DPACK=${FW_SHADER_PACK} -DEXE=$<TARGET_FILE:FrameWarpPresenter>
                          -DSRC=${CMAKE_SOURCE_DIR}/src/presenter
                          -P ${CMAKE_SOURCE_DIR}/cmake/verify_presenter.cmake
                  COMMENT "Checking the presenter is fresh and carries the current shaders")
add_dependencies(verify_presenter FrameWarpPresenter)
if(EXISTS "${LATEWARP_DLL}")
  add_custom_command(TARGET FrameWarpPresenter POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different "${LATEWARP_DLL}" "$<TARGET_FILE_DIR:FrameWarpPresenter>")
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(motion_search_tests tests/motion_search_tests.cpp)
  target_link_libraries(motion_search_tests PRIVATE fw_options)
  add_test(NAME motion_search COMMAND motion_search_tests)
  add_executable(camera_search_tests tests/camera_search_tests.cpp)
  target_link_libraries(camera_search_tests PRIVATE fw_options)
  add_test(NAME camera_search COMMAND camera_search_tests)
  # (E029: the add-on's own camera_search.cpp, compiled whole and driven through its callbacks on a fake Direct3D 11 device - what it
  # sends pinned to E028's; --bench times the constant-buffer write path)
  add_executable(camera_search_d3d11_tests tests/camera_search_d3d11_tests.cpp src/addon/game_cost.cpp src/common/inline_hook.cpp)
  target_link_libraries(camera_search_d3d11_tests PRIVATE fw_options d3d12)
  target_compile_definitions(camera_search_d3d11_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_include_directories(camera_search_d3d11_tests SYSTEM PRIVATE third_party/reshade/include third_party/imgui third_party/vulkan/include)
  set_target_properties(camera_search_d3d11_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
  add_test(NAME camera_search_d3d11 COMMAND camera_search_d3d11_tests)
  # (E030: the direct camera - the block, the add-on's pairing, the presenter's gate, followed into the estimator)
  add_executable(direct_camera_tests tests/direct_camera_tests.cpp src/addon/direct_camera.cpp src/addon/game_cost.cpp)
  target_link_libraries(direct_camera_tests PRIVATE fw_options)
  target_include_directories(direct_camera_tests SYSTEM PRIVATE third_party/reshade/include third_party/imgui)
  set_target_properties(direct_camera_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
  add_test(NAME direct_camera COMMAND direct_camera_tests)
  add_executable(pose_tests tests/pose_tests.cpp)
  target_link_libraries(pose_tests PRIVATE fw_options)
  add_test(NAME pose COMMAND pose_tests)
  add_executable(camera_replay tests/camera_replay.cpp)
  target_link_libraries(camera_replay PRIVATE fw_options)

  add_executable(motion_tests tests/motion_tests.cpp)
  target_link_libraries(motion_tests PRIVATE fw_options)
  add_test(NAME camera_motion COMMAND motion_tests)

  add_executable(estimator_tests tests/estimator_tests.cpp)
  target_link_libraries(estimator_tests PRIVATE fw_options)
  add_test(NAME camera_estimator COMMAND estimator_tests)

  add_executable(d3d11_tests tests/d3d11_tests.cpp src/addon/viewmodel_cover.cpp)
  target_link_libraries(d3d11_tests PRIVATE fw_options d3d11 d3d12 dxgi d3dcompiler)
  add_test(NAME d3d11_transport COMMAND d3d11_tests)
  # (E044: the first-person plane on Direct3D 12 - copied, measured, trusted and covered through the producer - and the probe's captures)
  add_executable(viewmodel_cover12_tests tests/viewmodel_cover12_tests.cpp src/addon/viewmodel_cover12.cpp src/addon/fp_capture.cpp src/addon/adapters/stalker2.cpp src/addon/adapters/toolkit/first_person.cpp
                 src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp)
  target_link_libraries(viewmodel_cover12_tests PRIVATE fw_options d3d12 dxgi d3dcompiler user32 advapi32)
  target_include_directories(viewmodel_cover12_tests SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  add_test(NAME viewmodel_cover12 COMMAND viewmodel_cover12_tests)
  set_tests_properties(viewmodel_cover12 PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
  # (E073: the producer over devices made anew, a resize and frames recorded ahead)
  add_executable(producer_device_tests tests/producer_device_tests.cpp src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp)
  target_link_libraries(producer_device_tests PRIVATE fw_options d3d11 d3d12 dxgi d3dcompiler user32 advapi32)
  target_include_directories(producer_device_tests SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  add_test(NAME producer_device COMMAND producer_device_tests)
  set_tests_properties(producer_device PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
  # (...the probe's own events under a real ReShade: not a CTest, it needs ReShade's dxgi.dll beside it - see the file)
  add_executable(fp_probe_harness tests/fp_probe_harness.cpp src/addon/fp_probe.cpp src/addon/fp_capture.cpp src/addon/input_feed.cpp src/addon/producer.cpp
                 src/addon/viewmodel_cover12.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp)
  target_link_libraries(fp_probe_harness PRIVATE fw_options d3d12 dxgi d3dcompiler user32 advapi32)
  target_include_directories(fp_probe_harness SYSTEM PRIVATE third_party/reshade/include third_party/imgui third_party/vulkan/include)
  # (E050: pipelines compiled while extra devices come and go: not a CTest either - see the file)
  add_executable(device_churn_harness tests/device_churn_harness.cpp)
  target_link_libraries(device_churn_harness PRIVATE fw_options d3d12 dxgi d3dcompiler)
  # (E050: the game's end under a real ReShade and the add-on: neither - see the file)
  add_library(exit_harness_sl SHARED tests/exit_harness_sl.cpp)
  target_link_libraries(exit_harness_sl PRIVATE fw_options)
  set_target_properties(exit_harness_sl PROPERTIES OUTPUT_NAME sl.interposer RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/exit_harness")
  add_executable(exit_harness tests/exit_harness.cpp)
  target_link_libraries(exit_harness PRIVATE fw_options d3d12 dxgi user32)
  set_target_properties(exit_harness PROPERTIES OUTPUT_NAME Stalker2-Win64-Shipping RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/exit_harness")
  # (E084: a made-up game for the whole of FrameWarp, run by tools/test_game.py: neither, it needs a display)
  add_executable(test_game tests/test_game.cpp)
  target_link_libraries(test_game PRIVATE fw_options d3d11 d3d12 dxgi d3dcompiler user32 winmm)
  target_include_directories(test_game PRIVATE src)
  set_target_properties(test_game PROPERTIES OUTPUT_NAME FrameWarpTestGame RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test_game")
  add_executable(hook_tests tests/hook_tests.cpp src/common/inline_hook.cpp)
  target_link_libraries(hook_tests PRIVATE fw_options)
  add_test(NAME inline_hook COMMAND hook_tests)
  add_executable(hud_learn_tests tests/hud_learn_tests.cpp)
  target_link_libraries(hud_learn_tests PRIVATE fw_options)
  target_include_directories(hud_learn_tests PRIVATE src)
  add_test(NAME hud_learn COMMAND hud_learn_tests)
  add_executable(fourth_pattern_tests tests/fourth_pattern_tests.cpp)
  target_link_libraries(fourth_pattern_tests PRIVATE fw_options)
  target_include_directories(fourth_pattern_tests PRIVATE src)
  add_test(NAME fourth_pattern COMMAND fourth_pattern_tests)
  add_executable(sl_read_tests tests/sl_read_tests.cpp)
  target_link_libraries(sl_read_tests PRIVATE fw_options)
  target_include_directories(sl_read_tests PRIVATE src)
  add_test(NAME sl_read COMMAND sl_read_tests)
  add_executable(memory_guard_tests tests/memory_guard_tests.cpp)
  target_link_libraries(memory_guard_tests PRIVATE fw_options)
  target_include_directories(memory_guard_tests PRIVATE src)
  add_test(NAME memory_guard COMMAND memory_guard_tests)
  add_executable(play_judge_tests tests/play_judge_tests.cpp)
  target_link_libraries(play_judge_tests PRIVATE fw_options)
  add_test(NAME play_judge COMMAND play_judge_tests)
  add_executable(present_lead_tests tests/present_lead_tests.cpp)
  target_link_libraries(present_lead_tests PRIVATE fw_options)
  add_test(NAME present_lead COMMAND present_lead_tests)
  add_executable(latewarp_state_tests tests/latewarp_state_tests.cpp)
  target_link_libraries(latewarp_state_tests PRIVATE fw_options)
  target_include_directories(latewarp_state_tests PRIVATE src)
  add_test(NAME latewarp_state COMMAND latewarp_state_tests)
  add_executable(adapter_tests tests/adapter_tests.cpp src/addon/input_feed.cpp src/addon/adapters/xray.cpp src/addon/adapters/stalker2.cpp src/addon/adapters/toolkit/first_person.cpp)
  target_link_libraries(adapter_tests PRIVATE fw_options)
  target_include_directories(adapter_tests PRIVATE src)
  add_test(NAME adapter_host COMMAND adapter_tests)
  # (E063: the adapters' toolkit, rule by rule: no engine, no game)
  add_executable(toolkit_tests tests/toolkit_tests.cpp)
  target_link_libraries(toolkit_tests PRIVATE fw_options)
  add_test(NAME toolkit COMMAND toolkit_tests)
  # (E048: finding S.T.A.L.K.E.R. 2's engine on a made-up image, the reading of its view; the real exe as argument: the same on it)
  add_executable(stalker2_engine_tests tests/stalker2_engine_tests.cpp src/addon/adapters/stalker2.cpp src/addon/adapters/toolkit/first_person.cpp)
  target_link_libraries(stalker2_engine_tests PRIVATE fw_options)
  target_include_directories(stalker2_engine_tests PRIVATE src)
  add_test(NAME stalker2_engine COMMAND stalker2_engine_tests)
  # (E048: its view turn - the real hooks on a made-up game; a recorded stalker2_view.csv as argument: the gain on it)
  add_executable(stalker2_turn_tests tests/stalker2_turn_tests.cpp src/addon/input_feed.cpp src/addon/game_cost.cpp)
  target_link_libraries(stalker2_turn_tests PRIVATE fw_options)
  target_include_directories(stalker2_turn_tests PRIVATE src)
  target_include_directories(stalker2_turn_tests SYSTEM PRIVATE third_party/reshade/include third_party/imgui)
  add_test(NAME stalker2_turn COMMAND stalker2_turn_tests)
  # (E073: X-Ray's camera hooks taken out and put in again)
  add_executable(xray_view_tests tests/xray_view_tests.cpp src/addon/adapters/xray_input.cpp src/addon/adapters/toolkit/mouse_observer.cpp src/addon/input_feed.cpp src/addon/direct_camera.cpp src/addon/game_cost.cpp)
  target_link_libraries(xray_view_tests PRIVATE fw_options)
  target_include_directories(xray_view_tests PRIVATE src)
  target_include_directories(xray_view_tests SYSTEM PRIVATE third_party/reshade/include third_party/imgui)
  add_test(NAME xray_view COMMAND xray_view_tests)
  # (E028: the game-thread cost recorder - exclusive accounting, threads, windows, the files' rows, no allocation while timing)
  add_executable(game_cost_tests tests/game_cost_tests.cpp src/addon/game_cost.cpp)
  target_link_libraries(game_cost_tests PRIVATE fw_options)
  add_test(NAME game_cost COMMAND game_cost_tests)
  add_executable(mouse_arbiter_tests tests/mouse_arbiter_tests.cpp)
  target_link_libraries(mouse_arbiter_tests PRIVATE fw_options)
  add_test(NAME mouse_arbiter COMMAND mouse_arbiter_tests)
  add_executable(frame_cap_tests tests/frame_cap_tests.cpp)
  target_link_libraries(frame_cap_tests PRIVATE fw_options)
  add_test(NAME frame_cap COMMAND frame_cap_tests)
  # (E022: the real observer on a real raw input registration in the test's own process; injects a few balanced relative moves
  # through SendInput - FW_TEST_MOUSE_MOVES=1 opts into those checks)
  add_executable(foreground_mouse_tests tests/foreground_mouse_tests.cpp src/addon/adapters/toolkit/mouse_observer.cpp src/addon/game_cost.cpp)
  target_link_libraries(foreground_mouse_tests PRIVATE fw_options user32)
  add_test(NAME foreground_mouse COMMAND foreground_mouse_tests)
  set_tests_properties(foreground_mouse PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

  # E033: pure-CPU verification of NVIDIA hybrid module checks and routing safeguards.
  add_executable(latewarp_hybrid_tests tests/latewarp_hybrid_tests.cpp)
  target_link_libraries(latewarp_hybrid_tests PRIVATE fw_presenter_core)
  set_target_properties(latewarp_hybrid_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
  add_test(NAME latewarp_hybrid COMMAND latewarp_hybrid_tests)

  # E033: decisive GPU test for NVIDIA 310.7 NoWarpMask and trusted HUD semantics.
  # Kept out of FrameWarp/ (so another version next to the presenter cannot shadow --latewarp-dir) and out of default CTest
  # (it needs NVIDIA's 310.7 and the GPU to itself); run serially with --latewarp-dir <310.7 folder>.
  add_executable(latewarp_mask_tests tests/latewarp_mask_tests.cpp src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
  add_dependencies(latewarp_mask_tests shader_pack)
  target_link_libraries(latewarp_mask_tests PRIVATE fw_presenter_core user32 dxgi)
  target_include_directories(latewarp_mask_tests SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  set_target_properties(latewarp_mask_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

  # E038: the parity harness - what reaches NVIDIA Latewarp in NVIDIA mode per scenario, written out to compare two builds.
  # Not a CTest: it needs 310.7 (--latewarp-dir) and the GPU to itself. Outside FrameWarp/, as latewarp_mask_tests.
  add_executable(latewarp_parity_harness tests/latewarp_parity_harness.cpp src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
  add_dependencies(latewarp_parity_harness shader_pack)
  target_link_libraries(latewarp_parity_harness PRIVATE fw_presenter_core user32 dxgi)
  target_include_directories(latewarp_parity_harness SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  set_target_properties(latewarp_parity_harness PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL" LINK_FLAGS "/ENTRY:wmainCRTStartup")

  # E049: captured game frames through mask, renderer and NVIDIA Latewarp, turned to any camera (tools/warp_bench.py). Not a CTest: it
  # needs 310.7, captures and the GPU to itself.
  add_executable(warp_bench tests/warp_bench.cpp src/addon/viewmodel_cover12.cpp src/addon/adapters/toolkit/first_person.cpp src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
  add_dependencies(warp_bench shader_pack)
  target_link_libraries(warp_bench PRIVATE fw_presenter_core user32 dxgi d3dcompiler)
  target_include_directories(warp_bench SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  set_target_properties(warp_bench PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL" LINK_FLAGS "/ENTRY:wmainCRTStartup")

  # GPU coverage and previous-colour history tests.
  add_executable(renderer_defer_tests tests/renderer_defer_tests.cpp src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
  add_dependencies(renderer_defer_tests shader_pack)
  target_link_libraries(renderer_defer_tests PRIVATE fw_presenter_core user32 dxgi)
  target_include_directories(renderer_defer_tests SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  set_target_properties(renderer_defer_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
                        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/FrameWarp")
  add_test(NAME renderer_defer COMMAND renderer_defer_tests WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/FrameWarp")
  set_tests_properties(renderer_defer PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

  # E078: black bars - the rule, then the whole path on the GPU. Warped pictures only with --latewarp-dir <310.7 folder>.
  add_executable(black_bars_tests tests/black_bars_tests.cpp src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
  add_dependencies(black_bars_tests shader_pack)
  target_link_libraries(black_bars_tests PRIVATE fw_presenter_core user32 dxgi)
  target_include_directories(black_bars_tests SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  set_target_properties(black_bars_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
                        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/FrameWarp")
  add_test(NAME black_bars COMMAND black_bars_tests WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/FrameWarp")
  set_tests_properties(black_bars PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

  # E049: the scenery behind the hands, remembered (GPU, no vendor files).
  add_executable(fill_behind_tests tests/fill_behind_tests.cpp)
  target_link_libraries(fill_behind_tests PRIVATE fw_presenter_core)
  set_target_properties(fill_behind_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
  add_test(NAME fill_behind COMMAND fill_behind_tests)
  set_tests_properties(fill_behind PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

  # E077: things moving by themselves carried on between the game's frames (GPU, no vendor files; through NVIDIA Latewarp: warp_bench, "set objects 1").
  add_executable(object_motion_tests tests/object_motion_tests.cpp)
  target_link_libraries(object_motion_tests PRIVATE fw_presenter_core)
  set_target_properties(object_motion_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL" LINK_FLAGS "/ENTRY:wmainCRTStartup")
  add_test(NAME object_motion COMMAND object_motion_tests)
  set_tests_properties(object_motion PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

  # End-to-end on the real GPU: producer on one device, presenter renderer + Latewarp on another.
  add_executable(pipeline_tests tests/pipeline_tests.cpp src/addon/input_feed.cpp src/addon/producer.cpp src/addon/vk_transport.cpp src/addon/game_cost.cpp "${CMAKE_BINARY_DIR}/shaders.rc")
  add_dependencies(pipeline_tests shader_pack)  # (the built-in shaders, as the presenter has them - checked below)
  target_link_libraries(pipeline_tests PRIVATE fw_presenter_core user32 dxgi)
  target_include_directories(pipeline_tests SYSTEM PRIVATE third_party/reshade/include third_party/vulkan/include)
  set_target_properties(pipeline_tests PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
                        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/FrameWarp")
  add_test(NAME pipeline COMMAND pipeline_tests WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/FrameWarp")
  set_tests_properties(pipeline PROPERTIES TIMEOUT 60)
endif()

install(TARGETS FrameWarpAddon RUNTIME DESTINATION .)
install(TARGETS FrameWarpPresenter RUNTIME DESTINATION FrameWarp)
if(EXISTS "${LATEWARP_DLL}")
  install(FILES "${LATEWARP_DLL}" DESTINATION FrameWarp)
endif()

# Optional local additions (not part of the repository).
include(dev/dev.cmake OPTIONAL)
