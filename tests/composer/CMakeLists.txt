# SPDX-License-Identifier: GPL-2.0-or-later
# WP32 build & test suite for gfx/buffers.c and guest/composer/core.
# Project maintainer: EreCore (Dean Schroeder)

set(_wp32_root "${CMAKE_SOURCE_DIR}")

if(NX2P_TARGET STREQUAL "host")
  add_library(nx2_buffers_nogl STATIC
    ${_wp32_root}/gfx/buffers.c
    ${_wp32_root}/gfx/buffers_gl.c
    ${_wp32_root}/gfx/yuv.c
  )
  target_include_directories(nx2_buffers_nogl PUBLIC ${_wp32_root}/gfx ${_wp32_root}/host/include ${_wp32_root}/common)
  target_link_libraries(nx2_buffers_nogl PUBLIC nx2diag pthread m)

  add_executable(test_buffers_sim test_buffers_sim.c)
  target_compile_options(test_buffers_sim PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(test_buffers_sim PRIVATE nx2_buffers_nogl nx2diag m)
  add_test(NAME composer_buffers_sim COMMAND test_buffers_sim ${CMAKE_CURRENT_BINARY_DIR}/scratch-sim)
  set_tests_properties(composer_buffers_sim PROPERTIES TIMEOUT 60)

  add_library(nx2_composer_core STATIC ${_wp32_root}/guest/composer/core/nx2_composer_core.c)
  target_include_directories(nx2_composer_core PUBLIC ${_wp32_root}/guest/composer/core ${_wp32_root}/common)
  target_compile_options(nx2_composer_core PRIVATE -std=c11 -Wall -Wextra -Werror)
  target_link_libraries(nx2_composer_core PUBLIC pthread m)

  add_executable(test_composer_unit test_composer_unit.c)
  target_compile_options(test_composer_unit PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(test_composer_unit PRIVATE nx2_composer_core)
  add_test(NAME composer_core_unit COMMAND test_composer_unit)
  set_tests_properties(composer_core_unit PROPERTIES TIMEOUT 30)

  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(WP32_EGL QUIET egl glesv2)
  endif()
  if(NOT WP32_EGL_FOUND)
    find_path(WP32_EGL_INC EGL/egl.h)
    find_library(WP32_EGL_LIB EGL)
    find_library(WP32_GLES_LIB GLESv2)
    if(WP32_EGL_INC AND WP32_EGL_LIB AND WP32_GLES_LIB)
      set(WP32_EGL_FOUND TRUE)
      set(WP32_EGL_INCLUDE_DIRS "${WP32_EGL_INC}")
      set(WP32_EGL_LIBRARIES "${WP32_EGL_LIB}" "${WP32_GLES_LIB}")
    endif()
  endif()

  if(WP32_EGL_FOUND)
    set(_mesa_env
      "EGL_PLATFORM=surfaceless;${NX2P_MESA}"
      "LIBGL_ALWAYS_SOFTWARE=1"
      "LP_NUM_THREADS=1"
      "MESA_SHADER_CACHE_DISABLE=true"
    )
    if(EXISTS /usr/share/glvnd/egl_vendor.d/50_mesa.json)
      list(APPEND _mesa_env "__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json")
    endif()

    set(_mesa_srcs
      test_buffers_mesa.c
      ${_wp32_root}/gfx/buffers.c
      ${_wp32_root}/gfx/buffers_gl.c
    ${_wp32_root}/gfx/yuv.c
    )

    add_executable(test_buffers_mesa ${_mesa_srcs})
    target_compile_definitions(test_buffers_mesa PRIVATE NX2P_BUF_WITH_GL=1)
    target_include_directories(test_buffers_mesa PRIVATE ${_wp32_root}/gfx ${WP32_EGL_INCLUDE_DIRS})
    target_compile_options(test_buffers_mesa PRIVATE -O2 -Wall -Wextra -Werror)
    target_link_libraries(test_buffers_mesa PRIVATE ${WP32_EGL_LIBRARIES} nx2diag pthread m)
    foreach(_part images copies shared states)
      add_test(NAME composer_buffers_mesa_${_part} COMMAND test_buffers_mesa ${_part})
      set_tests_properties(composer_buffers_mesa_${_part} PROPERTIES TIMEOUT 120 ENVIRONMENT "${_mesa_env}")
    endforeach()

    add_executable(test_buffers_mesa_asan ${_mesa_srcs})
    target_compile_definitions(test_buffers_mesa_asan PRIVATE NX2P_BUF_WITH_GL=1)
    target_include_directories(test_buffers_mesa_asan PRIVATE ${_wp32_root}/gfx ${WP32_EGL_INCLUDE_DIRS})
    target_compile_options(test_buffers_mesa_asan PRIVATE -O2 -g -fno-omit-frame-pointer
      -fsanitize=address,undefined -Wall -Wextra -Werror)
    target_link_options(test_buffers_mesa_asan PRIVATE -fsanitize=address,undefined)
    target_link_libraries(test_buffers_mesa_asan PRIVATE ${WP32_EGL_LIBRARIES} nx2diag pthread m)
    foreach(_part images copies shared states)
      add_test(NAME composer_buffers_mesa_asan_${_part} COMMAND test_buffers_mesa_asan ${_part})
      set_tests_properties(composer_buffers_mesa_asan_${_part} PROPERTIES TIMEOUT 120
        ENVIRONMENT "${_mesa_env};ASAN_OPTIONS=detect_leaks=1")
    endforeach()

    add_executable(test_buffers_mesa_tsan ${_mesa_srcs})
    target_compile_definitions(test_buffers_mesa_tsan PRIVATE NX2P_BUF_WITH_GL=1)
    target_include_directories(test_buffers_mesa_tsan PRIVATE ${_wp32_root}/gfx ${WP32_EGL_INCLUDE_DIRS})
    target_compile_options(test_buffers_mesa_tsan PRIVATE -O2 -g -fno-omit-frame-pointer
      -fsanitize=thread -Wall -Wextra -Werror)
    target_link_options(test_buffers_mesa_tsan PRIVATE -fsanitize=thread)
    target_link_libraries(test_buffers_mesa_tsan PRIVATE ${WP32_EGL_LIBRARIES} nx2diag pthread m)
    # Mesa and LLVM are not built for the race checker: what they do inside looks like races.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/tsan.supp" "called_from_lib:libgallium\nrace:libgallium\ndeadlock:libLLVM\ndeadlock:libgallium\n")
    foreach(_part images copies shared states)
      add_test(NAME composer_buffers_mesa_tsan_${_part} COMMAND test_buffers_mesa_tsan ${_part})
      set_tests_properties(composer_buffers_mesa_tsan_${_part} PROPERTIES TIMEOUT 300
        ENVIRONMENT "${_mesa_env};TSAN_OPTIONS=second_deadlock_stack=1:suppressions=${CMAKE_CURRENT_BINARY_DIR}/tsan.supp")
    endforeach()
  else()
    message(STATUS "WP32: EGL/GLESv2 not found on host, skipping Mesa buffer tests")
  endif()
endif()

if(NX2P_TARGET STREQUAL "sim")
  add_library(nx2_buffers_sim STATIC
    ${_wp32_root}/gfx/buffers.c
    ${_wp32_root}/gfx/buffers_gl.c
    ${_wp32_root}/gfx/yuv.c
  )
  target_compile_definitions(nx2_buffers_sim PUBLIC NX2P_SIM_BUILD=1)
  target_compile_options(nx2_buffers_sim PRIVATE -Wall -Wextra -Werror)
  target_include_directories(nx2_buffers_sim PUBLIC ${_wp32_root}/gfx ${_wp32_root}/host/include ${_wp32_root}/common)
  target_link_libraries(nx2_buffers_sim PUBLIC nx2diag pthread m)

  add_executable(test_buffers_sim test_buffers_sim.c)
  target_compile_options(test_buffers_sim PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(test_buffers_sim PRIVATE nx2_buffers_sim nx2diag)
  add_test(NAME composer_buffers_sim COMMAND test_buffers_sim ${CMAKE_CURRENT_BINARY_DIR}/scratch-sim)
  set_tests_properties(composer_buffers_sim PROPERTIES TIMEOUT 60)

  add_library(nx2_composer_core_sim STATIC ${_wp32_root}/guest/composer/core/nx2_composer_core.c)
  target_include_directories(nx2_composer_core_sim PUBLIC ${_wp32_root}/guest/composer/core ${_wp32_root}/common)
  target_compile_options(nx2_composer_core_sim PRIVATE -std=c11 -Wall -Wextra -Werror)
  target_link_libraries(nx2_composer_core_sim PUBLIC pthread m)

  add_executable(test_composer_unit_sim test_composer_unit.c)
  target_compile_options(test_composer_unit_sim PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(test_composer_unit_sim PRIVATE nx2_composer_core_sim)
  add_test(NAME composer_core_sim COMMAND test_composer_unit_sim)
  set_tests_properties(composer_core_sim PROPERTIES TIMEOUT 30)
endif()
