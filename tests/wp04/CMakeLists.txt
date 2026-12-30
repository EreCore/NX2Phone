# SPDX-License-Identifier: GPL-2.0-or-later
# Tests for WP04 (M8 GPU measurement probe).
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "switch2")
  return()
endif()

set(_wp04_root "${CMAKE_CURRENT_SOURCE_DIR}/../..")

set(_gpu_srcs
  ${_wp04_root}/probes/gpu_list.c
  ${_wp04_root}/probes/gpu_util.c
  ${_wp04_root}/probes/gpu_m8.c
  ${_wp04_root}/probes/gpu_share.c
  ${_wp04_root}/probes/gpu_bench.c
)

# Pure helper tests + no-EGL SKIP path (runs on both host and static sim).
add_executable(test_wp04_unit test_wp04_unit.c ${_gpu_srcs})
target_compile_definitions(test_wp04_unit PRIVATE NX2P_STAGE="S0")
target_include_directories(test_wp04_unit PRIVATE ${_wp04_root}/probes ${_wp04_root}/diag/src)
target_link_libraries(test_wp04_unit PRIVATE nx2host nx2diag nx2plog)
add_test(NAME wp04_unit COMMAND test_wp04_unit ${CMAKE_CURRENT_BINARY_DIR}/scratch-wp04-unit)
set_tests_properties(wp04_unit PROPERTIES TIMEOUT 60)

# Full M8 probe test on PC with Mesa surfaceless software rendering.
if(NX2P_TARGET STREQUAL "host")
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(WP04_EGL QUIET egl glesv2)
  endif()
  if(NOT WP04_EGL_FOUND)
    find_path(WP04_EGL_INC EGL/egl.h)
    find_library(WP04_EGL_LIB EGL)
    find_library(WP04_GLES_LIB GLESv2)
    if(WP04_EGL_INC AND WP04_EGL_LIB AND WP04_GLES_LIB)
      set(WP04_EGL_FOUND TRUE)
      set(WP04_EGL_INCLUDE_DIRS "${WP04_EGL_INC}")
      set(WP04_EGL_LIBRARIES "${WP04_EGL_LIB}" "${WP04_GLES_LIB}")
    endif()
  endif()
  if(WP04_EGL_FOUND)
    add_executable(test_wp04_gpu
      test_wp04_gpu.c
      ${_gpu_srcs}
      ${_wp04_root}/probes/runner.c
      ${_wp04_root}/probes/app_sim.c
    )
    target_compile_definitions(test_wp04_gpu PRIVATE NX2P_STAGE="S0" NX2P_HAVE_EGL=1)
    target_include_directories(test_wp04_gpu PRIVATE
      ${_wp04_root}/probes
      ${_wp04_root}/diag/src
      ${WP04_EGL_INCLUDE_DIRS}
    )
    target_link_libraries(test_wp04_gpu PRIVATE nx2host nx2diag nx2plog ${WP04_EGL_LIBRARIES})
    add_test(NAME wp04_gpu_mesa COMMAND test_wp04_gpu ${CMAKE_CURRENT_BINARY_DIR}/scratch-wp04-gpu)
    # name the driver, otherwise a PC with another vendor's card measures that card
    set(_wp04_env "EGL_PLATFORM=surfaceless" "LIBGL_ALWAYS_SOFTWARE=1" "NX2P_KEYS=+")
    if(EXISTS /usr/share/glvnd/egl_vendor.d/50_mesa.json)
      list(APPEND _wp04_env "__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json")
    endif()
    set_tests_properties(wp04_gpu_mesa PROPERTIES TIMEOUT 120 ENVIRONMENT "${_wp04_env}")
  else()
    message(STATUS "WP04: EGL/GLESv2 not found on host, skipping test_wp04_gpu")
  endif()
endif()
