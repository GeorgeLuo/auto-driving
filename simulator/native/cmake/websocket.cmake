# Automa's Chase reader expects a complete JSON document in one text frame.
# IXWebSocket 11.4.6 fragments VGA responses and has no public fragment-size
# option. Change only the send threshold in a build-local translation unit.
# Keep the original receive buffer, headers and shared source tree intact.
function(preserve_camera_framing)
  set(transport_dir "${ixwebsocket_SOURCE_DIR}/ixwebsocket")
  set(transport "${transport_dir}/IXWebSocketTransport.cpp")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${transport}")
  file(READ "${transport}" upstream)
  string(REPLACE "if (wireSize < kChunkSize)" "if (wireSize <= 1024 * 1024)"
    adapted "${upstream}")
  if(adapted STREQUAL upstream)
    message(FATAL_ERROR "Check the IXWebSocket send threshold against the native message limit")
  endif()
  set(local_transport "${CMAKE_CURRENT_BINARY_DIR}/IXWebSocketTransport.cpp")
  file(CONFIGURE OUTPUT "${local_transport}" CONTENT "${adapted}" @ONLY)
  set_source_files_properties("${transport}" TARGET_DIRECTORY ixwebsocket
    PROPERTIES HEADER_FILE_ONLY ON)
  set_source_files_properties("${local_transport}" TARGET_DIRECTORY ixwebsocket
    PROPERTIES INCLUDE_DIRECTORIES "${transport_dir}")
  target_sources(ixwebsocket PRIVATE "${local_transport}")

  # Retain the transport's additional MIT notice for the app bundle.
  string(FIND "${upstream}" "*/" notice_end)
  string(SUBSTRING "${upstream}" 0 ${notice_end} notice)
  set(ix_transport_notice "${notice}*/" PARENT_SCOPE)
endfunction()
preserve_camera_framing()
