cmake_minimum_required(VERSION 3.24)
project(automa_native_sim LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(FetchContent)
set(USE_TLS OFF CACHE BOOL "Loopback prototype" FORCE)
set(USE_ZLIB OFF CACHE BOOL "No WebSocket compression" FORCE)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
FetchContent_Declare(ixwebsocket
  URL https://codeload.github.com/machinezone/IXWebSocket/tar.gz/refs/tags/v11.4.6
  URL_HASH SHA256=c024334f8e45980836c67008979a884d6dcc5ef067dd2eb1fa7241f4c17ddc32)
FetchContent_Declare(json
  URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.11.3
  URL_HASH SHA256=0d8ef5af7f9794e3263480193c491549b2ba6cc74bb018906202ada498a79406)
FetchContent_MakeAvailable(ixwebsocket json)
include(cmake/websocket.cmake)
find_package(JPEG REQUIRED)
find_package(Threads REQUIRED)
add_library(sim_core src/core/json.cpp src/core/fields.cpp)
target_include_directories(sim_core PUBLIC src)
target_link_libraries(sim_core PUBLIC nlohmann_json::nlohmann_json)

add_library(sim_scene src/scene/asset_loader.cpp src/scene/gltf_asset_loader.cpp
  src/scene/map_loader.cpp src/scene/material.cpp src/scene/texture_image.cpp)
target_include_directories(sim_scene SYSTEM PRIVATE third_party/cgltf third_party/stb_image)
target_link_libraries(sim_scene PUBLIC sim_core)

add_library(sim_physics src/physics/vehicle.cpp src/physics/object_motion.cpp)
target_link_libraries(sim_physics PUBLIC sim_scene sim_core)

# Each backend owns its implementation sources under src/render/<name>/.
file(GLOB renderer_sources CONFIGURE_DEPENDS "src/render/*/*.cpp")
add_library(sim_render ${renderer_sources})
target_link_libraries(sim_render PUBLIC sim_scene sim_core PRIVATE Threads::Threads)

add_library(sim_sensor src/sensor/camera.cpp src/sensor/jpeg.cpp src/sensor/picar.cpp src/sensor/profile.cpp)
# Vectorize square roots on nonnegative signals without enabling fast-math.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set_source_files_properties(src/sensor/picar.cpp PROPERTIES
    COMPILE_OPTIONS "-fno-math-errno;-fno-trapping-math")
endif()
target_link_libraries(sim_sensor PUBLIC sim_core PRIVATE JPEG::JPEG)

add_library(sim_protocol src/server/world.cpp src/server/observer.cpp src/server/protocol.cpp src/server/renderers.cpp)
target_link_libraries(sim_protocol PUBLIC sim_physics sim_render sim_sensor sim_scene)

set(default_map "${CMAKE_CURRENT_SOURCE_DIR}/maps/chaser-depth-obstacles.json")
set(asset_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets")
add_library(sim_server src/server/server.cpp src/server/command.cpp)
target_link_libraries(sim_server PUBLIC sim_protocol ixwebsocket Threads::Threads)
target_compile_options(sim_server PRIVATE -Wall -Wextra -Wpedantic)
add_executable(automa-native-sim src/server/main.cpp)
target_link_libraries(automa-native-sim PRIVATE sim_server)
target_compile_definitions(automa-native-sim PRIVATE
  DEFAULT_CONFIG="${default_map}" DEFAULT_ASSETS="${asset_directory}")

add_executable(native-sim-tour tools/tour.cpp)
target_link_libraries(native-sim-tour PRIVATE sim_protocol)
target_compile_definitions(native-sim-tour PRIVATE SIM_ASSETS="${asset_directory}")

add_executable(native-sim-dataset tools/dataset/main.cpp tools/dataset/runner.cpp)
target_link_libraries(native-sim-dataset PRIVATE sim_protocol)
target_compile_definitions(native-sim-dataset PRIVATE SIM_ASSETS="${asset_directory}")
target_compile_options(native-sim-dataset PRIVATE -Wall -Wextra -Wpedantic)

add_executable(native-sim-bench EXCLUDE_FROM_ALL tools/bench/main.cpp tools/bench/stress.cpp)
target_link_libraries(native-sim-bench PRIVATE sim_protocol)
target_compile_definitions(native-sim-bench PRIVATE
  SIM_ASSETS="${asset_directory}" SIM_MAPS="${CMAKE_CURRENT_SOURCE_DIR}/maps")
target_compile_options(native-sim-bench PRIVATE -Wall -Wextra -Wpedantic)

foreach(target sim_core sim_scene sim_physics sim_render sim_sensor sim_protocol)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

enable_testing()
add_executable(native_sim_tests tests/core.cpp)
target_link_libraries(native_sim_tests PRIVATE sim_protocol)
add_test(NAME native_sim_core COMMAND native_sim_tests
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/reference.json ${default_map} ${asset_directory})
add_executable(native_sim_regression tests/regression.cpp)
target_link_libraries(native_sim_regression PRIVATE sim_protocol)
add_test(NAME native_sim_regression COMMAND native_sim_regression
  ${default_map} ${CMAKE_CURRENT_SOURCE_DIR}/tests/native-baseline.json ${asset_directory})
add_executable(native_sim_scene tests/scene.cpp tools/bench/stress.cpp)
target_include_directories(native_sim_scene PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(native_sim_scene PRIVATE sim_protocol)
add_test(NAME native_sim_scene COMMAND native_sim_scene ${default_map} ${asset_directory}
  ${CMAKE_CURRENT_SOURCE_DIR}/maps/showcase.json ${CMAKE_CURRENT_SOURCE_DIR}/maps/showcase-boxes.json
  ${CMAKE_CURRENT_SOURCE_DIR}/maps/room-run6.json)
add_test(NAME native_sim_include_graph COMMAND ${CMAKE_COMMAND}
  -Dsource_dir=${CMAKE_CURRENT_SOURCE_DIR}/src -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/include-graph.cmake)
# Exercise the existing Automa wire reader when Python is available. The
# native application and offline tools require no Python environment.
find_package(Python3 3.11 QUIET COMPONENTS Interpreter)
function(python_test name script)
  if(Python3_Interpreter_FOUND)
    add_test(NAME ${name} COMMAND Python3::Interpreter -I -S -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/${script}" ${ARGN})
    set_tests_properties(${name} PROPERTIES TIMEOUT 40)
  endif()
endfunction()
python_test(native_sim_stream stream.py "$<TARGET_FILE:automa-native-sim>")

add_executable(native_sim_dataset_tests tests/dataset.cpp tools/dataset/runner.cpp)
target_include_directories(native_sim_dataset_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(native_sim_dataset_tests PRIVATE sim_protocol)
target_compile_options(native_sim_dataset_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME native_sim_dataset COMMAND native_sim_dataset_tests
  ${default_map} ${CMAKE_CURRENT_SOURCE_DIR}/tools/dataset/example-spec.json ${asset_directory})

# Offline motion priors for the run 6 photo registration tool.
add_executable(native-fit-motion EXCLUDE_FROM_ALL tools/fit/motion.cpp)
target_link_libraries(native-fit-motion PRIVATE sim_protocol)
target_compile_definitions(native-fit-motion PRIVATE SIM_ASSETS="${asset_directory}")

# Offline lab tools and desktop share the simulator and run format. The
# unattended targets have no dependency on the desktop or its event loop.
add_library(sim_lab src/lab/files.cpp src/lab/survey.cpp src/lab/tape.cpp src/lab/drive.cpp src/lab/views.cpp
  src/lab/images.cpp src/lab/trial.cpp src/lab/recording.cpp src/lab/slice.cpp src/lab/ghost.cpp
  src/lab/feedback_state.cpp src/lab/lockstep.cpp src/lab/plan.cpp src/lab/check.cpp
  src/lab/check_report.cpp src/lab/overview.cpp src/lab/lettering.cpp src/lab/clearance.cpp
  src/lab/floor_plan.cpp src/lab/comparison.cpp src/lab/comparison_report.cpp src/lab/case_checker.cpp
  src/lab/drive_pair.cpp src/lab/drive_states.cpp src/lab/sha256.cpp src/lab/layout.cpp src/lab/scene.cpp
  src/lab/pictures.cpp src/lab/scene_edit.cpp src/lab/scene_file.cpp)
target_link_libraries(sim_lab PUBLIC sim_protocol PRIVATE Threads::Threads JPEG::JPEG)
target_compile_options(sim_lab PRIVATE -Wall -Wextra -Wpedantic)

function(lab_test name)
  add_executable(native_sim_${name} tests/${name}.cpp)
  target_link_libraries(native_sim_${name} PRIVATE sim_lab)
  target_compile_options(native_sim_${name} PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME native_sim_${name} COMMAND native_sim_${name} ${default_map} ${asset_directory})
endfunction()
lab_test(survey)
lab_test(fidelity)
lab_test(tape)
lab_test(drive)
lab_test(observer)
lab_test(profile)
lab_test(picar)
lab_test(photograph)
lab_test(recording)
lab_test(rc)
lab_test(object_motion)
lab_test(studio)
lab_test(trial)
lab_test(ghost)
lab_test(slice)
lab_test(feedback_state)
lab_test(lockstep)
lab_test(check)
lab_test(compare)
lab_test(drive_pair)
lab_test(map)
lab_test(scene_edit)

add_library(sim_lab_commands STATIC tools/check.cpp tools/compare.cpp tools/ghost.cpp tools/lockstep.cpp
  tools/map.cpp tools/replay.cpp tools/trial.cpp)
target_link_libraries(sim_lab_commands PUBLIC sim_lab)
target_compile_options(sim_lab_commands PRIVATE -Wall -Wextra -Wpedantic)

function(lab_tool name)
  add_executable(native-sim-${name} tools/lab_main.cpp)
  target_link_libraries(native-sim-${name} PRIVATE sim_lab_commands)
  target_compile_definitions(native-sim-${name} PRIVATE
    LAB_COMMAND=${name}_command SIM_ASSETS="${asset_directory}")
  target_compile_options(native-sim-${name} PRIVATE -Wall -Wextra -Wpedantic)
endfunction()
lab_tool(replay)
lab_tool(trial)
lab_tool(ghost)
lab_tool(lockstep)
lab_tool(check)
lab_tool(compare)
lab_tool(map)
python_test(native_sim_lockstep_client lockstep.py "$<TARGET_FILE:native-sim-lockstep>")
python_test(native_sim_check_command check.py "$<TARGET_FILE:native-sim-check>" "$<TARGET_FILE:native-sim-lockstep>")
python_test(native_sim_compare_policies compare.py "$<TARGET_FILE:native-sim-compare>")
python_test(native_sim_map_command map.py "$<TARGET_FILE:native-sim-map>" "$<TARGET_FILE:native-sim-check>"
  "$<TARGET_FILE:native-sim-lockstep>" "$<TARGET_FILE:native-sim-replay>")

option(NATIVE_SIM_LAB "Build the interactive Chase Lab desktop app" OFF)
if(NATIVE_SIM_LAB)
  find_package(ZLIB 1.2.9 REQUIRED)
  add_library(sim_lab_desktop STATIC src/lab/desktop/application.cpp src/lab/desktop/display.cpp
    src/lab/desktop/canvas.cpp src/lab/desktop/feedback.cpp
    src/lab/desktop/feedback_image.cpp src/lab/desktop/feedback_review.cpp src/lab/desktop/markup.cpp
    src/lab/desktop/comparison_view.cpp src/lab/desktop/comparison_display.cpp src/lab/desktop/editor.cpp
    src/lab/desktop/editor_display.cpp)
  target_compile_options(sim_lab_desktop PRIVATE -Wall -Wextra -Wpedantic)
  target_link_libraries(sim_lab_desktop PUBLIC sim_lab ZLIB::ZLIB)

  add_executable(chase-lab MACOSX_BUNDLE src/lab/desktop/main.cpp src/lab/desktop/remote.cpp
    src/lab/desktop/inspect.cpp)
  target_compile_options(chase-lab PRIVATE -Wall -Wextra -Wpedantic)
  target_link_libraries(chase-lab PRIVATE sim_lab_desktop sim_lab_commands sim_server)
  include(cmake/desktop.cmake)
  foreach(name markup feedback_image feedback comparison_view editor)
    add_executable(native_sim_${name} tests/${name}.cpp)
    target_link_libraries(native_sim_${name} PRIVATE sim_lab_desktop)
    target_compile_options(native_sim_${name} PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME native_sim_${name} COMMAND native_sim_${name} "${CMAKE_CURRENT_SOURCE_DIR}")
  endforeach()
  set_tests_properties(native_sim_comparison_view native_sim_editor PROPERTIES TIMEOUT 120)
  add_test(NAME native_sim_desktop COMMAND ${CMAKE_COMMAND}
    "-Dapp=$<TARGET_FILE:chase-lab>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/desktop.cmake")
  set_tests_properties(native_sim_desktop PROPERTIES TIMEOUT 120)
  python_test(native_sim_desktop_stream stream.py "$<TARGET_FILE:chase-lab>" automa-native-sim)
  python_test(native_sim_desktop_lockstep lockstep.py "$<TARGET_FILE:chase-lab>" native-sim-lockstep)
  python_test(native_sim_desktop_check check.py "$<TARGET_FILE:chase-lab>")
  python_test(native_sim_desktop_compare compare.py "$<TARGET_FILE:chase-lab>")
  python_test(native_sim_desktop_map map.py "$<TARGET_FILE:chase-lab>")
endif()
