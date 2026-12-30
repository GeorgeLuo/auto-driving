# The desktop locates its resources relative to the executable, including
# when Finder launches a relocated bundle with an unrelated working directory.
if(APPLE)
  # Homebrew can provide SDL 2 through a compatibility library that loads
  # SDL 3 before main. Link native SDL 2 directly for a relocatable app.
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(lab_sdl
    URL https://codeload.github.com/libsdl-org/SDL/tar.gz/refs/tags/release-2.32.4
    TLS_VERIFY TRUE)
  FetchContent_MakeAvailable(lab_sdl)
  target_link_libraries(sim_lab_desktop PUBLIC SDL2::SDL2-static)
  set_target_properties(chase-lab PROPERTIES OUTPUT_NAME "Chase Lab"
    MACOSX_BUNDLE_BUNDLE_NAME "Chase Lab"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.automa.chase-lab"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
    MACOSX_BUNDLE_BUNDLE_VERSION "1"
    SKIP_BUILD_RPATH YES)
  set(resources "$<TARGET_BUNDLE_CONTENT_DIR:chase-lab>/Resources")
else()
  find_package(SDL2 2.0.18 CONFIG REQUIRED)
  target_link_libraries(sim_lab_desktop PUBLIC SDL2::SDL2)
  set(resources "$<TARGET_FILE_DIR:chase-lab>/Resources")
endif()
file(GLOB_RECURSE lab_files CONFIGURE_DEPENDS "assets/*" "maps/*.json")
set_property(TARGET chase-lab APPEND PROPERTY LINK_DEPENDS "${lab_files}")
foreach(tree assets maps)
  add_custom_command(TARGET chase-lab POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/${tree}" "${resources}/${tree}"
    VERBATIM)
endforeach()

set(notices
  "METRICS-UI-LICENSE"
  "third_party/cgltf/LICENSE"
  "third_party/stb_image/LICENSE"
  "${json_SOURCE_DIR}/LICENSE.MIT"
  "${ixwebsocket_SOURCE_DIR}/LICENSE.txt")
if(APPLE)
  list(APPEND notices "${lab_sdl_SOURCE_DIR}/LICENSE.txt")
endif()
set(notice_file "${CMAKE_CURRENT_BINARY_DIR}/ThirdParty.txt")
file(WRITE "${notice_file}" "Chase Lab uses SDL 2 (zlib license), system zlib and libjpeg-turbo.\n"
  "This software is based in part on the work of the Independent JPEG Group.\n")
file(APPEND "${notice_file}" "\n${ix_transport_notice}\n")
foreach(file IN LISTS notices)
  file(READ "${file}" license)
  file(APPEND "${notice_file}" "\n${license}\n")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${notices})
set_property(TARGET chase-lab APPEND PROPERTY LINK_DEPENDS
  "${CMAKE_CURRENT_LIST_FILE};${notice_file}")
add_custom_command(TARGET chase-lab POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy "${notice_file}" "${resources}/ThirdParty.txt"
  VERBATIM)

if(APPLE)
  set(bundle_script "${CMAKE_CURRENT_LIST_DIR}/bundle.sh")
  set_property(TARGET chase-lab APPEND PROPERTY LINK_DEPENDS "${bundle_script}")
  target_link_options(chase-lab PRIVATE -Wl,-headerpad_max_install_names)
  add_custom_command(TARGET chase-lab POST_BUILD
    COMMAND bash "${bundle_script}" "$<TARGET_BUNDLE_DIR:chase-lab>" "$<TARGET_FILE:chase-lab>"
      "$<TARGET_FILE:JPEG::JPEG>"
    VERBATIM)
endif()
