# SPDX-License-Identifier: GPL-2.0-or-later
# NX2Phone-S3: SurfaceFlinger and the boot animation of the phone system, the first picture.
# NX2Phone-S4 (s4/): the same, started by the phone system's own init.
# NX2Phone (s5/): the whole system with its own start script and Java, the release.
# NX2Phone-Dev: the same program, and the developer's PC can connect to it (bridge/).
# Project maintainer: EreCore (Dean Schroeder)
set(_frame ${CMAKE_SOURCE_DIR}/s1/tests.c)
foreach(_part stage apps picture status animation control front again memory secret net remote update)
  list(APPEND _frame ${CMAKE_SOURCE_DIR}/stage/${_part}.c)
endforeach()
set(_stage_NX2Phone-S3 3)
set(_stage_NX2Phone-S4 4)
set(_stage_NX2Phone 5)
set(_stage_NX2Phone-Dev 5)
if(TARGET nx2gfx AND NX2P_TARGET STREQUAL "switch2")
  foreach(_p NX2Phone-S3 NX2Phone-S4 NX2Phone NX2Phone-Dev)
    set(_n ${_stage_${_p}})
    nx2p_program(${_p} S${_n} ${_frame} ${CMAKE_SOURCE_DIR}/s${_n}/main.c)
    target_include_directories(${_p} PRIVATE ${CMAKE_SOURCE_DIR}/stage ${CMAKE_SOURCE_DIR}/s1)
    target_link_libraries(${_p} nx2gfx nx2rt nx2kernel)
  endforeach()
elseif(TARGET nx2gfx AND NX2P_TARGET STREQUAL "sim")
  # The simulator has a GPU only through Mesa for ARM64, see tests/picture.
  set(_mesa "${CMAKE_SOURCE_DIR}/external/tools/mesa-arm64/usr/lib/aarch64-linux-gnu")
  if(EXISTS "${_mesa}/libEGL.so.1" AND EXISTS /usr/include/GLES3/gl3.h)
    set(_k "${CMAKE_BINARY_DIR}/khronos")   # the PC's headers of these four are the same for every machine
    file(MAKE_DIRECTORY "${_k}")
    foreach(_d EGL GLES2 GLES3 KHR)
      file(CREATE_LINK /usr/include/${_d} "${_k}/${_d}" SYMBOLIC)
    endforeach()
    foreach(_p NX2Phone-S3 NX2Phone-S4 NX2Phone NX2Phone-Dev)
      set(_n ${_stage_${_p}})
      nx2p_program(${_p} S${_n} ${_frame} ${CMAKE_SOURCE_DIR}/s${_n}/main.c
        ${CMAKE_SOURCE_DIR}/tests/picture/sim_gl_host.c ${CMAKE_SOURCE_DIR}/host/common/gpu_egl.c ${CMAKE_SOURCE_DIR}/gfx/buffers.c ${CMAKE_SOURCE_DIR}/gfx/buffers_gl.c ${CMAKE_SOURCE_DIR}/gfx/yuv.c)
      target_compile_definitions(${_p} PRIVATE NX2P_BUF_WITH_GL=1)
      target_include_directories(${_p} PRIVATE ${CMAKE_SOURCE_DIR}/stage ${CMAKE_SOURCE_DIR}/s1 "${_k}")
      set_property(TARGET ${_p} PROPERTY LINK_OPTIONS -no-pie "-Wl,-rpath-link,${_mesa}" -Wl,--allow-shlib-undefined)
      target_link_libraries(${_p} nx2gfx nx2rt nx2kernel "${_mesa}/libEGL.so.1" "${_mesa}/libGLESv2.so.2")
    endforeach()
    # why it does not start is still there on the last screen
    add_test(NAME refuse COMMAND ${CMAKE_SOURCE_DIR}/tests/picture/refuse.sh $<TARGET_FILE:NX2Phone> ${CMAKE_BINARY_DIR}/scratch-refuse)
    set_tests_properties(refuse PROPERTIES TIMEOUT 90)
    # needs the disk with parts of the official package: tools/disk/picture_disk.sh
    if(EXISTS "${CMAKE_SOURCE_DIR}/build-package/picture/root.000")
      # Mesa 26.2.2 with Zink as on the console, if it was fetched (tools/simgraphics); llvmpipe otherwise
      set(_console "${CMAKE_SOURCE_DIR}/external/tools/mesa-arm64-console")
      if(EXISTS "${_console}/lavapipe.json")
        set(_graphics GRAPHICS=console)
      endif()
      add_test(NAME s3_picture COMMAND ${CMAKE_COMMAND} -E env ${_graphics} ${CMAKE_SOURCE_DIR}/tests/picture/s3.sh $<TARGET_FILE:NX2Phone-S3>
               ${CMAKE_SOURCE_DIR}/build-package/picture ${CMAKE_BINARY_DIR}/scratch-s3 60)
      # the whole driver of the console with its shader compiler; the chip is imitated and draws nothing
      if(EXISTS "${_console}/chip/chip.so")
        add_test(NAME s3_picture_chip COMMAND ${CMAKE_COMMAND} -E env GRAPHICS=chip ${CMAKE_SOURCE_DIR}/tests/picture/s3.sh $<TARGET_FILE:NX2Phone-S3>
                 ${CMAKE_SOURCE_DIR}/build-package/picture ${CMAKE_BINARY_DIR}/scratch-s3-chip 45)
        set_tests_properties(s3_picture_chip PROPERTIES TIMEOUT 120)
      endif()
      # with signed return addresses and keys of its own for each thread, as the console may have them
      add_test(NAME s3_picture_signed COMMAND ${CMAKE_COMMAND} -E env CPU=signed ${CMAKE_SOURCE_DIR}/tests/picture/s3.sh $<TARGET_FILE:NX2Phone-S3> ${CMAKE_SOURCE_DIR}/build-package/picture
               ${CMAKE_BINARY_DIR}/scratch-s3-signed 60)
      add_test(NAME s4_init_picture COMMAND ${CMAKE_SOURCE_DIR}/tests/picture/s3.sh $<TARGET_FILE:NX2Phone-S4> ${CMAKE_SOURCE_DIR}/build-package/picture
               ${CMAKE_BINARY_DIR}/scratch-s4 75)
      add_test(NAME s3_crash COMMAND ${CMAKE_SOURCE_DIR}/tests/picture/s3-crash.sh $<TARGET_FILE:NX2Phone-S3> ${CMAKE_SOURCE_DIR}/build-package/picture
               ${CMAKE_BINARY_DIR}/scratch-s3-crash)
      add_test(NAME s3_crash_picture COMMAND ${CMAKE_SOURCE_DIR}/tests/picture/s3-crash.sh $<TARGET_FILE:NX2Phone-S3> ${CMAKE_SOURCE_DIR}/build-package/picture
               ${CMAKE_BINARY_DIR}/scratch-s3-crash-picture first_picture)
      set_tests_properties(s3_picture s3_picture_signed s3_crash s3_crash_picture PROPERTIES TIMEOUT 120)
      set_tests_properties(s4_init_picture PROPERTIES TIMEOUT 140)
    endif()
  endif()
endif()
