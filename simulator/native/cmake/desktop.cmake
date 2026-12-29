# The desktop locates its resources relative to the executable, including
# when Finder launches a relocated bundle with an unrelated working directory.
if(APPLE)
  set_target_properties(chase-lab PROPERTIES OUTPUT_NAME "Chase Lab"
    MACOSX_BUNDLE_BUNDLE_NAME "Chase Lab"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.automa.chase-lab"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
    MACOSX_BUNDLE_BUNDLE_VERSION "1"
    SKIP_BUILD_RPATH YES)
  set(resources "$<TARGET_BUNDLE_CONTENT_DIR:chase-lab>/Resources")
else()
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
set(notice_file "${CMAKE_CURRENT_BINARY_DIR}/ThirdParty.txt")
file(WRITE "${notice_file}" "Chase Lab uses SDL 2 (zlib license) and libjpeg-turbo.\n"
  "Builds using sdl2-compat also use SDL 3 (both under the zlib license).\n"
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
  # Some SDL 2 installations are compatibility libraries that load SDL 3
  # at runtime. Keep the search path relative to the relocated executable.
  find_library(LAB_SDL3_LIBRARY NAMES SDL3.0 SDL3)
  if(LAB_SDL3_LIBRARY)
    set_property(TARGET chase-lab APPEND PROPERTY LINK_DEPENDS "${LAB_SDL3_LIBRARY}")
  endif()
  target_link_options(chase-lab PRIVATE -Wl,-headerpad_max_install_names
    "-Wl,-rpath,@executable_path/../Frameworks")
  add_custom_command(TARGET chase-lab POST_BUILD
    COMMAND bash "${bundle_script}" "$<TARGET_BUNDLE_DIR:chase-lab>" "$<TARGET_FILE:chase-lab>"
      "$<TARGET_FILE:SDL2::SDL2>" "$<TARGET_FILE:JPEG::JPEG>" "${LAB_SDL3_LIBRARY}"
    VERBATIM)
endif()
