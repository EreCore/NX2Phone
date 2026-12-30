# SPDX-License-Identifier: GPL-2.0-or-later
# Regression tests for guest teardown and compressed disks.
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "host" AND EXISTS /usr/include/GLES3/gl31.h)
  add_executable(test_egl_reap reap.c ${CMAKE_SOURCE_DIR}/host/common/gpu_egl.c
    ${CMAKE_SOURCE_DIR}/gfx/buffers.c ${CMAKE_SOURCE_DIR}/gfx/buffers_gl.c ${CMAKE_SOURCE_DIR}/gfx/yuv.c)
  target_compile_definitions(test_egl_reap PRIVATE NX2P_BUF_WITH_GL=1)
  target_link_libraries(test_egl_reap PRIVATE nx2host EGL GLESv2)
  add_test(NAME egl_reap COMMAND test_egl_reap)
  set_tests_properties(egl_reap PROPERTIES TIMEOUT 30 ENVIRONMENT
    "${NX2P_MESA};EGL_PLATFORM=surfaceless;LIBGL_ALWAYS_SOFTWARE=true;LP_NUM_THREADS=1;MESA_SHADER_CACHE_DISABLE=true")
  add_executable(test_egl_views views.c ${CMAKE_SOURCE_DIR}/host/common/gpu_egl.c
    ${CMAKE_SOURCE_DIR}/gfx/buffers.c ${CMAKE_SOURCE_DIR}/gfx/buffers_gl.c ${CMAKE_SOURCE_DIR}/gfx/yuv.c)
  target_compile_definitions(test_egl_views PRIVATE NX2P_BUF_WITH_GL=1)
  target_link_libraries(test_egl_views PRIVATE nx2host EGL GLESv2)
  add_test(NAME egl_views COMMAND test_egl_views)
  set_tests_properties(egl_views PROPERTIES TIMEOUT 30 ENVIRONMENT
    "MALLOC_PERTURB_=165;${NX2P_MESA};EGL_PLATFORM=surfaceless;LIBGL_ALWAYS_SOFTWARE=true;LP_NUM_THREADS=1;MESA_SHADER_CACHE_DISABLE=true")
endif()
