# SPDX-License-Identifier: GPL-2.0-or-later
# What Codex found in its review before the third round on the console (WP45): each test failed before its correction.
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2rt)
  foreach(_n wake bundle)
    add_executable(wp45_${_n} ${_n}.c)
    target_link_libraries(wp45_${_n} nx2rt)
    add_test(NAME wp45_${_n} COMMAND wp45_${_n})
  endforeach()
  # a guest's wake reaches a thread that waits in the host
  set_tests_properties(wp45_wake PROPERTIES ENVIRONMENT "NX2P_FIBERS=0;NX2SIM_PROFILE=mkw;NX2SIM_DATA=anywhere" TIMEOUT 20)
  # a hole in the room of a bundle leaves the addresses to the bundle
  set_tests_properties(wp45_bundle PROPERTIES ENVIRONMENT "NX2SIM_PROFILE=mkw;NX2SIM_DATA=anywhere" TIMEOUT 20)
endif()

# graphics that do not start end again instead of waiting for a thread that has gone
if(NX2P_TARGET STREQUAL "host" AND TARGET test_buffers_mesa)
  add_executable(wp45_egl egl.c ${CMAKE_SOURCE_DIR}/gfx/buffers_gl.c ${CMAKE_SOURCE_DIR}/gfx/yuv.c)
  target_include_directories(wp45_egl PRIVATE ${CMAKE_SOURCE_DIR}/gfx)
  target_compile_definitions(wp45_egl PRIVATE NX2P_BUF_WITH_GL=1)
  target_link_options(wp45_egl PRIVATE -Wl,--wrap=eglBindAPI)
  target_link_libraries(wp45_egl PRIVATE EGL GLESv2 nx2diag pthread)
  add_test(NAME wp45_egl COMMAND wp45_egl)
  set_tests_properties(wp45_egl PROPERTIES TIMEOUT 20 ENVIRONMENT
    "EGL_PLATFORM=surfaceless;LIBGL_ALWAYS_SOFTWARE=1;LP_NUM_THREADS=1;MESA_SHADER_CACHE_DISABLE=true")
endif()
