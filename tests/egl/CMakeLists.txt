# SPDX-License-Identifier: GPL-2.0-or-later
# Tests and freestanding bionic build/verification for WP30 guest EGL/GLES drivers.
# Project maintainer: EreCore (Dean Schroeder)

set(NX2_EGL_SRC_DIR "${CMAKE_SOURCE_DIR}/guest/egl")
set(NX2_BIONIC_MAP "${CMAKE_SOURCE_DIR}/external/android_bionic/libc/libc.map.txt")
set(NX2_AARCH64_GCC "${CMAKE_SOURCE_DIR}/external/toolchain/host/usr/bin/aarch64-linux-gnu-gcc")

# Freestanding bionic AArch64 shared libraries + ELF/symbol checker (built on host & sim).
if(NOT NX2P_TARGET STREQUAL "switch2" AND EXISTS "${NX2_AARCH64_GCC}")
  set(NX2_EGL_BIONIC_OUT "${CMAKE_CURRENT_BINARY_DIR}/bionic-aarch64")
  set(NX2_EGL_BIONIC_LIBS
    "${NX2_EGL_BIONIC_OUT}/libGLESv2_nx2.so"
    "${NX2_EGL_BIONIC_OUT}/libEGL_nx2.so"
    "${NX2_EGL_BIONIC_OUT}/libGLESv1_CM_nx2.so"
  )
  add_custom_command(
    OUTPUT ${NX2_EGL_BIONIC_LIBS}
    COMMAND ${CMAKE_COMMAND} -E env "AARCH64_CC=${NX2_AARCH64_GCC}"
            "${NX2_EGL_SRC_DIR}/build_bionic.sh" "${NX2_EGL_BIONIC_OUT}"
    DEPENDS
      "${NX2_EGL_SRC_DIR}/build_bionic.sh"
      "${NX2_EGL_SRC_DIR}/bionic_libc_stub.c"
      "${NX2_EGL_SRC_DIR}/bionic_inc/sys/ioctl.h"
      "${NX2_EGL_SRC_DIR}/nx2_os.h"
      "${NX2_EGL_SRC_DIR}/nx2_win_abi.h"
      "${NX2_EGL_SRC_DIR}/nx2_egl_abi.h"
      "${NX2_EGL_SRC_DIR}/nx2_glsl_rewrite.h"
      "${NX2_EGL_SRC_DIR}/nx2_glsl_rewrite.c"
      "${NX2_EGL_SRC_DIR}/nx2_glesv2.c"
      "${NX2_EGL_SRC_DIR}/nx2_egl.c"
      "${NX2_EGL_SRC_DIR}/nx2_glesv1_cm.c"
      "${CMAKE_SOURCE_DIR}/common/nx2p_gfx.h"
    COMMENT "Building freestanding bionic AArch64 EGL/GLES libraries"
    VERBATIM
  )
  add_custom_target(nx2_egl_bionic ALL DEPENDS ${NX2_EGL_BIONIC_LIBS})

  if(EXISTS "${NX2_BIONIC_MAP}")
    add_test(NAME egl_bionic_elf_check
      COMMAND python3 "${NX2_EGL_SRC_DIR}/check_bionic_so.py"
              --bionic-map "${NX2_BIONIC_MAP}" "${NX2_EGL_BIONIC_OUT}")
  endif()
endif()

# PC x86-64 tests against headless Mesa (regular + AddressSanitizer).
if(NX2P_TARGET STREQUAL "host" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(test_glsl_rewrite
    test_glsl_rewrite.c
    "${NX2_EGL_SRC_DIR}/nx2_glsl_rewrite.c"
  )
  target_compile_definitions(test_glsl_rewrite PRIVATE NX2_EGL_HOST_TEST=1)
  target_compile_options(test_glsl_rewrite PRIVATE -UNDEBUG)
  add_test(NAME egl_glsl_rewrite COMMAND test_glsl_rewrite)

  add_executable(test_glsl_rewrite_asan
    test_glsl_rewrite.c
    "${NX2_EGL_SRC_DIR}/nx2_glsl_rewrite.c"
  )
  target_compile_definitions(test_glsl_rewrite_asan PRIVATE NX2_EGL_HOST_TEST=1)
  target_compile_options(test_glsl_rewrite_asan PRIVATE -UNDEBUG -fsanitize=address -fno-omit-frame-pointer)
  target_link_options(test_glsl_rewrite_asan PRIVATE -fsanitize=address)
  add_test(NAME egl_glsl_rewrite_asan COMMAND test_glsl_rewrite_asan)

  find_path(NX2_EGL_TEST_INC EGL/egl.h)
  find_library(NX2_EGL_TEST_EGL EGL)
  find_library(NX2_EGL_TEST_GLES2 GLESv2)
  if(NX2_EGL_TEST_INC AND NX2_EGL_TEST_EGL AND NX2_EGL_TEST_GLES2)
    set(NX2_EGL_TEST_SRCS
      test_egl.c
      mock_host_gfx.c
      mock_native_window.c
      "${NX2_EGL_SRC_DIR}/nx2_glsl_rewrite.c"
      "${NX2_EGL_SRC_DIR}/nx2_glesv2.c"
      "${NX2_EGL_SRC_DIR}/nx2_egl.c"
    )
    set(NX2_MESA_ENV
      "EGL_PLATFORM=surfaceless;${NX2P_MESA}"
      "LIBGL_ALWAYS_SOFTWARE=true"
      "GALLIUM_DRIVER=llvmpipe"
      "LP_NUM_THREADS=1"
      "MESA_SHADER_CACHE_DISABLE=true"
    )

    add_executable(test_egl ${NX2_EGL_TEST_SRCS})
    target_include_directories(test_egl PRIVATE ${NX2_EGL_TEST_INC})
    target_compile_definitions(test_egl PRIVATE NX2_EGL_HOST_TEST=1)
    target_compile_options(test_egl PRIVATE -UNDEBUG)
    target_link_libraries(test_egl PRIVATE ${NX2_EGL_TEST_EGL} ${NX2_EGL_TEST_GLES2} pthread m)
    add_test(NAME egl_pixel_suite COMMAND test_egl)
    set_tests_properties(egl_pixel_suite PROPERTIES TIMEOUT 20 ENVIRONMENT "${NX2_MESA_ENV}")

    add_executable(test_egl_asan ${NX2_EGL_TEST_SRCS})
    target_include_directories(test_egl_asan PRIVATE ${NX2_EGL_TEST_INC})
    target_compile_definitions(test_egl_asan PRIVATE NX2_EGL_HOST_TEST=1)
    target_compile_options(test_egl_asan PRIVATE -UNDEBUG -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(test_egl_asan PRIVATE -fsanitize=address)
    target_link_libraries(test_egl_asan PRIVATE ${NX2_EGL_TEST_EGL} ${NX2_EGL_TEST_GLES2} pthread m)
    add_test(NAME egl_pixel_suite_asan COMMAND test_egl_asan)
    set_tests_properties(egl_pixel_suite_asan PROPERTIES TIMEOUT 30 ENVIRONMENT
      "${NX2_MESA_ENV};ASAN_OPTIONS=detect_leaks=1")

    # The same tests with the buffers of the console behind the driver, once with
    # images and once as poor as the console is: contexts share, nothing else.
    add_executable(test_egl_real test_egl.c real_host_gfx.c mock_native_window.c
      "${NX2_EGL_SRC_DIR}/nx2_glsl_rewrite.c" "${NX2_EGL_SRC_DIR}/nx2_glesv2.c" "${NX2_EGL_SRC_DIR}/nx2_egl.c"
      "${CMAKE_SOURCE_DIR}/gfx/buffers.c" "${CMAKE_SOURCE_DIR}/gfx/buffers_gl.c" "${CMAKE_SOURCE_DIR}/gfx/yuv.c")
    target_include_directories(test_egl_real PRIVATE ${NX2_EGL_TEST_INC} "${CMAKE_SOURCE_DIR}/gfx")
    target_compile_definitions(test_egl_real PRIVATE NX2_EGL_HOST_TEST=1 NX2P_BUF_WITH_GL=1)
    target_compile_options(test_egl_real PRIVATE -UNDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(test_egl_real PRIVATE -fsanitize=address,undefined)
    target_link_libraries(test_egl_real PRIVATE ${NX2_EGL_TEST_EGL} ${NX2_EGL_TEST_GLES2} nx2diag pthread m)
    foreach(_san address thread)
      add_executable(test_import_${_san} test_import.c real_host_gfx.c
        "${NX2_EGL_SRC_DIR}/nx2_glsl_rewrite.c" "${NX2_EGL_SRC_DIR}/nx2_glesv2.c" "${NX2_EGL_SRC_DIR}/nx2_egl.c"
        "${CMAKE_SOURCE_DIR}/gfx/buffers.c" "${CMAKE_SOURCE_DIR}/gfx/buffers_gl.c" "${CMAKE_SOURCE_DIR}/gfx/yuv.c")
      target_include_directories(test_import_${_san} PRIVATE ${NX2_EGL_TEST_INC} "${CMAKE_SOURCE_DIR}/gfx")
      target_compile_definitions(test_import_${_san} PRIVATE NX2_EGL_HOST_TEST=1 NX2P_BUF_WITH_GL=1)
      target_compile_options(test_import_${_san} PRIVATE -UNDEBUG -fsanitize=${_san} -fno-omit-frame-pointer)
      target_link_options(test_import_${_san} PRIVATE -fsanitize=${_san})
      target_link_libraries(test_import_${_san} PRIVATE ${NX2_EGL_TEST_EGL} ${NX2_EGL_TEST_GLES2} nx2diag pthread m)
      foreach(_way images shared)
        add_test(NAME egl_import_${_way}_${_san} COMMAND test_import_${_san})
        set_tests_properties(egl_import_${_way}_${_san} PROPERTIES TIMEOUT 60 ENVIRONMENT
          "${NX2_MESA_ENV};ASAN_OPTIONS=detect_leaks=1;TSAN_OPTIONS=suppressions=${CMAKE_CURRENT_BINARY_DIR}/tsan.supp")
      endforeach()
      set_property(TEST egl_import_shared_${_san} APPEND PROPERTY ENVIRONMENT "NX2_TEST_SHARED=1")
    endforeach()
    # Mesa and LLVM are not built for the race checker: what they do inside looks like races.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/tsan.supp" "called_from_lib:libgallium\nrace:libgallium\ndeadlock:libLLVM\ndeadlock:libgallium\n")
    add_test(NAME egl_real_images COMMAND test_egl_real)
    add_test(NAME egl_real_shared COMMAND test_egl_real)
    set_tests_properties(egl_real_images PROPERTIES TIMEOUT 60 ENVIRONMENT "${NX2_MESA_ENV};ASAN_OPTIONS=detect_leaks=1")
    set_tests_properties(egl_real_shared PROPERTIES TIMEOUT 60 ENVIRONMENT
      "${NX2_MESA_ENV};ASAN_OPTIONS=detect_leaks=1;NX2_TEST_SHARED=1")
  endif()
endif()
