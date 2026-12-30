# SPDX-License-Identifier: GPL-2.0-or-later
# Towards the first picture: original programs of the package with our services.
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  nx2p_guest(picture_services services.c)

  # The runner with a GPU: the console's buffers on Mesa for ARM64, all under
  # QEMU. Not static as the others, Mesa comes as shared libraries.
  set(_mesa "${CMAKE_SOURCE_DIR}/external/tools/mesa-arm64/usr/lib/aarch64-linux-gnu")
  if(EXISTS "${_mesa}/libEGL.so.1" AND EXISTS /usr/include/GLES3/gl3.h)
    foreach(_d EGL GLES2 GLES3 KHR)   # the PC's headers of these four are the same for every machine
      file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/khronos")
      file(CREATE_LINK /usr/include/${_d} "${CMAKE_CURRENT_BINARY_DIR}/khronos/${_d}" SYMBOLIC)
    endforeach()
    add_executable(nx2run_gl ${CMAKE_SOURCE_DIR}/rt/tests/nx2run.c sim_gl_host.c ${CMAKE_SOURCE_DIR}/host/common/gpu_egl.c
      ${CMAKE_SOURCE_DIR}/gfx/buffers.c ${CMAKE_SOURCE_DIR}/gfx/buffers_gl.c ${CMAKE_SOURCE_DIR}/gfx/yuv.c)
    target_compile_definitions(nx2run_gl PRIVATE NX2P_BUF_WITH_GL=1)
    target_include_directories(nx2run_gl PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/khronos" ${CMAKE_SOURCE_DIR}/rt/tests)
    set_property(TARGET nx2run_gl PROPERTY LINK_OPTIONS -no-pie "-Wl,-rpath-link,${_mesa}" -Wl,--allow-shlib-undefined)
    target_link_libraries(nx2run_gl PRIVATE nx2rt "${_mesa}/libEGL.so.1" "${_mesa}/libGLESv2.so.2")
  else()
    message(STATUS "no Mesa for ARM64 (tools/simgraphics/fetch.py): the simulator has no GPU")
  endif()
endif()
