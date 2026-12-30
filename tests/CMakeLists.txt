# The tests, laid out as src is. pipeline/: both sides together. support/: what they share. harness/: programs run by hand or by
# tools/testing, no CTest.

# fw_program(<target> <file> [SOURCES <in src>...] [LIBS ...] [DEPENDS <targets built first>...] [RESHADE] [STATIC_CRT] [PRESENTER] [SHADERS] [WMAIN])
#   RESHADE: the add-on's third-party headers. PRESENTER: with the presenter's core. SHADERS: its built-in shaders too.
function(fw_program target file)
  cmake_parse_arguments(T "RESHADE;STATIC_CRT;PRESENTER;SHADERS;WMAIN" "" "SOURCES;LIBS;DEPENDS" ${ARGN})
  list(TRANSFORM T_SOURCES PREPEND "${PROJECT_SOURCE_DIR}/src/")
  add_executable(${target} ${file} ${T_SOURCES})
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(${target} PRIVATE fw_options ${T_LIBS})
  if(T_RESHADE)
    target_include_directories(${target} SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/reshade/include"
                               "${PROJECT_SOURCE_DIR}/third_party/imgui" "${PROJECT_SOURCE_DIR}/third_party/vulkan/include")
  endif()
  if(T_STATIC_CRT)
    set_target_properties(${target} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
  endif()
  if(T_PRESENTER)
    target_link_libraries(${target} PRIVATE fw_presenter_core)
    set_target_properties(${target} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
  endif()
  if(T_SHADERS)
    target_sources(${target} PRIVATE "${CMAKE_BINARY_DIR}/shaders.rc")
    set_source_files_properties("${CMAKE_BINARY_DIR}/shaders.rc" PROPERTIES OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/shaders.pack")
    add_dependencies(${target} shader_pack)
  endif()
  if(T_DEPENDS)
    add_dependencies(${target} ${T_DEPENDS})
  endif()
  if(T_WMAIN)
    set_target_properties(${target} PROPERTIES LINK_FLAGS "/ENTRY:wmainCRTStartup")
  endif()
endfunction()

# The same as a CTest. TIMEOUT <s>. ALONE: nothing beside it (the GPU, the mouse). BESIDE_PRESENTER: built and run in the presenter's folder.
function(fw_test name target file)
  cmake_parse_arguments(T "ALONE;BESIDE_PRESENTER" "TIMEOUT" "" ${ARGN})
  fw_program(${target} ${file} ${T_UNPARSED_ARGUMENTS})
  if(T_BESIDE_PRESENTER)
    set(folder "${CMAKE_BINARY_DIR}/$<CONFIG>/LARR")
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${folder}")
    add_test(NAME ${name} COMMAND ${target} WORKING_DIRECTORY "${folder}")
  else()
    add_test(NAME ${name} COMMAND ${target})
  endif()
  if(T_TIMEOUT)
    set_tests_properties(${name} PROPERTIES TIMEOUT ${T_TIMEOUT})
  endif()
  if(T_ALONE)
    set_tests_properties(${name} PROPERTIES RUN_SERIAL TRUE)
  endif()
endfunction()

set(cost addon/diagnostics/game_cost.cpp)
set(feed addon/camera/input_feed.cpp)
set(producer ${feed} addon/transport/producer.cpp addon/transport/vk_transport.cpp ${cost})
set(observer addon/adapters/toolkit/mouse_observer.cpp)
set(first_person addon/adapters/toolkit/first_person.cpp)

# --- the add-on ---
fw_test(inline_hook hook_tests addon/hook_tests.cpp SOURCES addon/support/inline_hook.cpp)
fw_test(sl_read sl_read_tests addon/sl_read_tests.cpp)
# (E140: the mouse lead - its books, its rules, the real hooks on this process's own raw input functions and DirectInput; --replay runs recordings through it)
fw_test(mouse_lead mouse_lead_tests addon/mouse_lead_tests.cpp SOURCES addon/camera/mouse_lead.cpp ${observer} ${cost} addon/support/inline_hook.cpp LIBS user32 dinput8 dxguid winmm RESHADE TIMEOUT 120)
fw_test(frame_cap frame_cap_tests addon/frame_cap_tests.cpp)
# (E143: what of the saved settings an update keeps)
fw_test(settings_store settings_store_tests addon/settings_store_tests.cpp)
# (E028: the game-thread cost recorder - exclusive accounting, threads, windows, the files' rows, no allocation while timing)
fw_test(game_cost game_cost_tests addon/game_cost_tests.cpp SOURCES ${cost})
# (E029: the add-on's own camera_search.cpp, compiled whole and driven through its callbacks on a fake Direct3D 11 device)
fw_test(camera_search_d3d11 camera_search_d3d11_tests addon/camera_search_d3d11_tests.cpp SOURCES ${cost} addon/support/inline_hook.cpp LIBS d3d12 RESHADE STATIC_CRT)
target_compile_definitions(camera_search_d3d11_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
# (HUD learning's add-on side: alternating shaders, loading screens, resize and device churn on a fake ReShade device)
fw_test(hud_points hud_points_tests addon/hud_points_tests.cpp SOURCES ${cost} RESHADE)
fw_test(d3d11_transport d3d11_tests addon/d3d11_tests.cpp SOURCES addon/viewmodel/viewmodel_cover.cpp addon/diagnostics/constants_probe.cpp LIBS d3d11 d3dcompiler)
# (E044: the first-person plane on Direct3D 12 - copied, measured, trusted and covered through the producer - and the probe's capture)
fw_test(viewmodel_cover12 viewmodel_cover12_tests addon/viewmodel_cover12_tests.cpp
        SOURCES addon/viewmodel/viewmodel_cover12.cpp addon/diagnostics/fp_capture.cpp addon/adapters/unreal5/stalker2.cpp ${first_person} ${producer}
        LIBS d3d12 dxgi d3dcompiler user32 advapi32 RESHADE TIMEOUT 60 ALONE)
# (E073: the producer over devices made anew, a resize and frames recorded ahead)
fw_test(producer_device producer_device_tests addon/producer_device_tests.cpp SOURCES ${producer}
        LIBS d3d11 d3d12 dxgi d3dcompiler user32 advapi32 RESHADE TIMEOUT 60 ALONE)

# --- the game adapters ---
fw_test(adapter_host adapter_tests adapters/adapter_tests.cpp SOURCES ${feed} addon/adapters/xray/xray.cpp addon/adapters/unreal5/stalker2.cpp
        addon/adapters/creation/creation.cpp addon/adapters/creation/fallout4.cpp ${first_person})
# (E063: the adapters' toolkit, rule by rule: no engine, no game)
fw_test(toolkit toolkit_tests adapters/toolkit_tests.cpp)
# (E048: finding S.T.A.L.K.E.R. 2's engine on a made-up image, the reading of its view; the real exe as argument: the same on it)
fw_test(stalker2_engine stalker2_engine_tests adapters/stalker2_engine_tests.cpp)
# (E048: its view turn - the real hooks on a made-up game; a recorded stalker2_view.csv as argument: the gain on it)
fw_test(stalker2_turn stalker2_turn_tests adapters/stalker2_turn_tests.cpp SOURCES ${feed} ${cost} RESHADE)
# (E073: X-Ray's camera hooks taken out and put in again)
fw_test(xray_view xray_view_tests adapters/xray_view_tests.cpp SOURCES addon/adapters/xray/xray_input.cpp ${observer} ${feed} addon/camera/direct_camera.cpp ${cost} RESHADE)
# (E092: finding Creation Engine on a made-up image, camera validation and turn math; real Fallout4.exe as optional argument)
fw_test(creation_engine creation_engine_tests adapters/creation_engine_tests.cpp)
# (E092: its view hooks, exact mouse timing and play state on a made-up game; recorded camera_probe.csv as optional argument)
fw_test(creation_view creation_view_tests adapters/creation_view_tests.cpp SOURCES addon/camera/direct_camera.cpp ${feed} ${cost} RESHADE)

# --- the presenter ---
fw_test(pose pose_tests presenter/pose_tests.cpp)
# (E145: 200 games that do not exist, their properties drawn at random, played through the presenter's camera code and judged)
fw_test(made_up_games made_up_games presenter/made_up_games.cpp TIMEOUT 300 ALONE)
fw_test(self_check self_check_tests presenter/self_check_tests.cpp)
fw_test(camera_motion motion_tests presenter/motion_tests.cpp)
fw_test(camera_estimator estimator_tests presenter/estimator_tests.cpp)
fw_test(camera_search camera_search_tests presenter/camera_search_tests.cpp)
fw_test(motion_search motion_search_tests presenter/motion_search_tests.cpp)
fw_test(hud_learn hud_learn_tests presenter/hud_learn_tests.cpp)
fw_test(memory_guard memory_guard_tests presenter/memory_guard_tests.cpp)
fw_test(frame_slots frame_slots_tests presenter/frame_slots_tests.cpp)
fw_test(dropout dropout_tests pipeline/dropout_tests.cpp)
fw_test(play_judge play_judge_tests presenter/play_judge_tests.cpp)
# (E132: the hands by the layer of depth they fill - the rule, then the renderer's path on the software adapter)
fw_test(near_layer near_layer_tests presenter/near_layer_tests.cpp SOURCES ${producer} LIBS user32 dxgi RESHADE PRESENTER SHADERS
        BESIDE_PRESENTER TIMEOUT 120)
fw_test(present_lead present_lead_tests presenter/present_lead_tests.cpp)
fw_test(mouse_arbiter mouse_arbiter_tests presenter/mouse_arbiter_tests.cpp)
fw_test(latewarp_state latewarp_state_tests presenter/latewarp_state_tests.cpp)
# (E033: which mask Latewarp gets, and its runtime's checks: CPU only)
fw_test(latewarp_hybrid latewarp_hybrid_tests presenter/latewarp_hybrid_tests.cpp PRESENTER)
# (GPU: coverage and the history of the picture before)
fw_test(renderer_defer renderer_defer_tests presenter/renderer_defer_tests.cpp SOURCES ${producer} LIBS user32 dxgi RESHADE PRESENTER SHADERS
        BESIDE_PRESENTER TIMEOUT 60 ALONE)
# (E078: black bars - the rule, then the whole path on the GPU. Warped pictures only with --latewarp-dir <310.7 folder>)
fw_test(black_bars black_bars_tests presenter/black_bars_tests.cpp SOURCES ${producer} LIBS user32 dxgi RESHADE PRESENTER SHADERS
        BESIDE_PRESENTER TIMEOUT 120 ALONE)
# (E049: the scenery behind the hands, remembered - GPU, no vendor files)
fw_test(fill_behind fill_behind_tests presenter/fill_behind_tests.cpp PRESENTER TIMEOUT 60 ALONE)
# (E118: HUD marks on things in the world, turned with the scenery - GPU, no vendor files)
fw_test(world_marks world_marks_tests presenter/world_marks_tests.cpp PRESENTER TIMEOUT 60 ALONE)
# (E077: things moving by themselves carried on between the game's frames - GPU, no vendor files; through Latewarp: warp_bench, "set objects 1")
fw_test(object_motion object_motion_tests presenter/object_motion_tests.cpp PRESENTER WMAIN TIMEOUT 120 ALONE)

# --- both sides ---
# (E030: the direct camera - the block, the add-on's pairing, the presenter's gate, followed into the estimator)
fw_test(direct_camera direct_camera_tests pipeline/direct_camera_tests.cpp SOURCES addon/camera/direct_camera.cpp ${cost} RESHADE STATIC_CRT)
# (E022: the real observer on a real raw input registration in the test's own process; injects a few balanced relative moves
# through SendInput - FW_TEST_MOUSE_MOVES=1 opts into those checks)
fw_test(foreground_mouse foreground_mouse_tests pipeline/foreground_mouse_tests.cpp SOURCES ${observer} ${cost} LIBS user32 TIMEOUT 60 ALONE)
# (end to end on the real GPU: the producer on one device, the presenter's renderer and Latewarp on another)
fw_test(pipeline pipeline_tests pipeline/pipeline_tests.cpp SOURCES ${producer} LIBS user32 dxgi RESHADE PRESENTER SHADERS BESIDE_PRESENTER TIMEOUT 60)

# One parallel MSBuild invocation for the deterministic checks. Tests with --rules-only run their CPU rules under check and full suite under CTest.
add_custom_target(check_binaries DEPENDS dropout_tests mouse_arbiter_tests play_judge_tests present_lead_tests
                  hud_learn_tests hud_points_tests frame_slots_tests latewarp_state_tests
                  mouse_lead_tests pose_tests made_up_games self_check_tests near_layer_tests fill_behind_tests black_bars_tests)

# --- programs, no CTest: left out of the default build (--target <name>), but for the test game ---
# (E050: pipelines compiled while extra devices come and go - see the file)
fw_program(device_churn_harness harness/device_churn_harness.cpp LIBS d3d12 dxgi d3dcompiler)
# (E050: the game's end under a real ReShade and the add-on - see the file)
add_library(exit_harness_sl SHARED EXCLUDE_FROM_ALL harness/exit_harness_sl.cpp)
target_link_libraries(exit_harness_sl PRIVATE fw_options)
set_target_properties(exit_harness_sl PROPERTIES OUTPUT_NAME sl.interposer RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/exit_harness")
fw_program(exit_harness harness/exit_harness.cpp LIBS d3d12 dxgi user32 DEPENDS exit_harness_sl)
set_target_properties(exit_harness PROPERTIES OUTPUT_NAME Stalker2-Win64-Shipping RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/exit_harness")
# (E084: a made-up game for the whole of it, run by tools/testing/test_game.py: it needs a display, and exit_harness_sl's DLL beside it)
fw_program(test_game harness/test_game.cpp SOURCES addon/support/inline_hook.cpp LIBS d3d11 d3d12 dxgi d3dcompiler user32 winmm DEPENDS exit_harness_sl RESHADE)
set_target_properties(test_game PROPERTIES OUTPUT_NAME LARRTestGame RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test_game")
# (E049: captured game frames through mask, renderer and Latewarp, turned to any camera - tools/testing/warp_bench.py. It needs 310.7,
# captures and the GPU to itself)
fw_program(warp_bench harness/warp_bench.cpp SOURCES addon/viewmodel/viewmodel_cover12.cpp ${first_person} ${producer}
           LIBS user32 dxgi d3dcompiler RESHADE PRESENTER SHADERS WMAIN)
# Arbitrary projection and history, no presenter or game (E134).
fw_program(latewarp_probe harness/latewarp_probe.cpp PRESENTER)
set_target_properties(device_churn_harness exit_harness warp_bench latewarp_probe PROPERTIES EXCLUDE_FROM_ALL TRUE)
