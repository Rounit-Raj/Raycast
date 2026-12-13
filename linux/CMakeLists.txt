cmake_minimum_required(VERSION 3.20)
project(raycast LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil)
pkg_check_modules(LIBDRM REQUIRED IMPORTED_TARGET libdrm)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
if(NOT WAYLAND_PROTOCOLS_DIR)
  set(WAYLAND_PROTOCOLS_DIR /usr/share/wayland-protocols)
endif()
message(STATUS "wayland-protocols dir: ${WAYLAND_PROTOCOLS_DIR}")

# ext-image-copy-capture refers to ext-image-capture-source, which refers to
# ext-foreign-toplevel-list, so all three are generated.
set(PROTOCOL_XMLS
  staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml
  staging/ext-image-capture-source/ext-image-capture-source-v1.xml
  staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml)

set(PROTO_OUT ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${PROTO_OUT})
set(PROTO_FILES)
foreach(rel IN LISTS PROTOCOL_XMLS)
  set(xml ${WAYLAND_PROTOCOLS_DIR}/${rel})
  if(NOT EXISTS ${xml})
    message(FATAL_ERROR "missing protocol XML: ${xml}")
  endif()
  get_filename_component(base ${xml} NAME_WE)
  add_custom_command(
    OUTPUT ${PROTO_OUT}/${base}-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${PROTO_OUT}/${base}-client-protocol.h
    DEPENDS ${xml})
  add_custom_command(
    OUTPUT ${PROTO_OUT}/${base}-protocol.c
    COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${PROTO_OUT}/${base}-protocol.c
    DEPENDS ${xml})
  list(APPEND PROTO_FILES
    ${PROTO_OUT}/${base}-client-protocol.h
    ${PROTO_OUT}/${base}-protocol.c)
endforeach()

add_library(wlproto STATIC ${PROTO_FILES})
target_include_directories(wlproto PUBLIC ${PROTO_OUT})
target_link_libraries(wlproto PUBLIC PkgConfig::WAYLAND_CLIENT)

add_executable(raycast-probe src/probe.cpp)
target_compile_options(raycast-probe PRIVATE -Wall -Wextra)
target_link_libraries(raycast-probe PRIVATE wlproto PkgConfig::FFMPEG)

add_executable(raycast-snap src/snap.cpp)
target_compile_options(raycast-snap PRIVATE -Wall -Wextra)
target_link_libraries(raycast-snap PRIVATE wlproto PkgConfig::LIBDRM)

add_executable(raycast-enc src/enc.cpp)
target_compile_options(raycast-enc PRIVATE -Wall -Wextra)
target_link_libraries(raycast-enc PRIVATE wlproto PkgConfig::FFMPEG)

add_executable(raycast-enc2 src/enc2.cpp)
target_compile_options(raycast-enc2 PRIVATE -Wall -Wextra)
target_link_libraries(raycast-enc2 PRIVATE wlproto PkgConfig::FFMPEG)

add_executable(raycast-stream src/stream.cpp)
target_compile_options(raycast-stream PRIVATE -Wall -Wextra)
target_link_libraries(raycast-stream PRIVATE wlproto PkgConfig::FFMPEG)
