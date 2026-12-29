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
find_package(JPEG REQUIRED)
find_package(Threads REQUIRED)
add_library(sim_core src/core/json.cpp)
target_include_directories(sim_core PUBLIC src)
target_link_libraries(sim_core PUBLIC nlohmann_json::nlohmann_json)

add_library(sim_scene src/scene/asset_loader.cpp src/scene/gltf_asset_loader.cpp
  src/scene/map_loader.cpp src/scene/material.cpp src/scene/texture_image.cpp)
target_include_directories(sim_scene SYSTEM PRIVATE third_party/cgltf third_party/stb_image)
target_link_libraries(sim_scene PUBLIC sim_core)

add_library(sim_physics src/physics/vehicle.cpp)
target_link_libraries(sim_physics PUBLIC sim_scene sim_core)

# Each backend owns its implementation sources under src/render/<name>/.
file(GLOB renderer_sources CONFIGURE_DEPENDS "src/render/*/*.cpp")
add_library(sim_render ${renderer_sources})
target_link_libraries(sim_render PUBLIC sim_scene sim_core PRIVATE Threads::Threads)

add_library(sim_sensor src/sensor/camera.cpp src/sensor/jpeg.cpp)
target_link_libraries(sim_sensor PUBLIC sim_core PRIVATE JPEG::JPEG)

add_library(sim_protocol src/server/world.cpp src/server/protocol.cpp src/server/renderers.cpp)
target_link_libraries(sim_protocol PUBLIC sim_physics sim_render sim_sensor sim_scene)

set(default_map "${CMAKE_CURRENT_SOURCE_DIR}/maps/chaser-depth-obstacles.json")
set(asset_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets")
add_executable(automa-native-sim src/server/main.cpp src/server/server.cpp)
target_link_libraries(automa-native-sim PRIVATE sim_protocol ixwebsocket Threads::Threads)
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
add_executable(native_sim_scene tests/scene.cpp)
target_link_libraries(native_sim_scene PRIVATE sim_protocol)
add_test(NAME native_sim_scene COMMAND native_sim_scene ${default_map} ${asset_directory}
  ${CMAKE_CURRENT_SOURCE_DIR}/maps/showcase.json ${CMAKE_CURRENT_SOURCE_DIR}/maps/showcase-boxes.json
  ${CMAKE_CURRENT_SOURCE_DIR}/maps/room-run6.json)
add_test(NAME native_sim_include_graph COMMAND ${CMAKE_COMMAND}
  -Dsource_dir=${CMAKE_CURRENT_SOURCE_DIR}/src -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/include-graph.cmake)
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
add_library(sim_lab src/lab/survey.cpp src/lab/tape.cpp src/lab/drive.cpp src/lab/views.cpp)
target_link_libraries(sim_lab PUBLIC sim_protocol PRIVATE Threads::Threads)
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

add_executable(native-sim-replay tools/replay.cpp)
target_link_libraries(native-sim-replay PRIVATE sim_lab)
target_compile_definitions(native-sim-replay PRIVATE SIM_ASSETS="${asset_directory}")
target_compile_options(native-sim-replay PRIVATE -Wall -Wextra -Wpedantic)

option(NATIVE_SIM_LAB "Build the interactive Chase Lab desktop app" OFF)
if(NATIVE_SIM_LAB)
  find_package(SDL2 2.0.18 CONFIG REQUIRED)
  add_executable(chase-lab MACOSX_BUNDLE src/lab/desktop/main.cpp src/server/server.cpp
    src/lab/desktop/application.cpp src/lab/desktop/canvas.cpp src/lab/desktop/display.cpp)
  target_compile_options(chase-lab PRIVATE -Wall -Wextra -Wpedantic)
  target_link_libraries(chase-lab PRIVATE sim_lab SDL2::SDL2 ixwebsocket Threads::Threads)
  include(cmake/desktop.cmake)
  add_test(NAME native_sim_desktop COMMAND chase-lab --smoke-test)
  set_tests_properties(native_sim_desktop PROPERTIES TIMEOUT 45)
  if(NOT APPLE)
    set_tests_properties(native_sim_desktop PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  endif()
endif()
