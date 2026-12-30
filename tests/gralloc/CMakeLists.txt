# SPDX-License-Identifier: GPL-2.0-or-later
# Tests for /dev/nx2gfx and guest/gralloc/core (host unit tests + QEMU simulator guests).
# Project maintainer: EreCore (Dean Schroeder)

set(_gralloc_core_srcs
  ${CMAKE_SOURCE_DIR}/guest/gralloc/core/nx2_gralloc_formats.c
  ${CMAKE_SOURCE_DIR}/guest/gralloc/core/nx2_gralloc_meta.c
  ${CMAKE_SOURCE_DIR}/guest/gralloc/core/nx2_gralloc_core.c
)

if(NX2P_TARGET STREQUAL "host")
  add_library(nx2gralloc_core STATIC ${_gralloc_core_srcs})
  target_include_directories(nx2gralloc_core PUBLIC ${CMAKE_SOURCE_DIR}/guest/gralloc/core)
  target_link_libraries(nx2gralloc_core PUBLIC pthread)

  add_executable(test_gralloc_unit test_gralloc_unit.c)
  target_link_libraries(test_gralloc_unit PRIVATE nx2gralloc_core)
  add_test(NAME gralloc_unit COMMAND test_gralloc_unit)
endif()

if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  # Simulator runner with our test-only /dev/nx2gfx host replacement (real memory + 60 Hz VSync).
  add_executable(nx2run_gfx ${CMAKE_SOURCE_DIR}/rt/tests/nx2run.c sim_gfx_host.c)
  target_include_directories(nx2run_gfx PRIVATE ${CMAKE_SOURCE_DIR}/rt/tests)
  target_link_libraries(nx2run_gfx PRIVATE nx2rt)

  nx2p_guest(nx2gfx_test guest_nx2gfx.c)
  nx2p_guest(gralloc_test guest_gralloc.c ${_gralloc_core_srcs})
  nx2p_guest(nx2gfx_nodev guest_nx2gfx_nodev.c)

  set_property(GLOBAL APPEND PROPERTY NX2P_GUEST_TESTS_GFX "gralloc_nx2gfx|0|/usr/bin/nx2gfx_test|" "gralloc_core|0|/usr/bin/gralloc_test|")
  string(REPLACE ";" " " _gralloc_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")

  add_test(NAME gralloc_nx2gfx COMMAND ${CMAKE_SOURCE_DIR}/tests/guest/run.sh
           $<TARGET_FILE:nx2run_gfx> ${NX2P_DISK}
           ${CMAKE_BINARY_DIR}/scratch-guest/gralloc_nx2gfx /usr/bin/nx2gfx_test)
  set_tests_properties(gralloc_nx2gfx PROPERTIES TIMEOUT 60 ENVIRONMENT "NX2P_EMU=${_gralloc_emu}")

  add_test(NAME gralloc_core COMMAND ${CMAKE_SOURCE_DIR}/tests/guest/run.sh
           $<TARGET_FILE:nx2run_gfx> ${NX2P_DISK}
           ${CMAKE_BINARY_DIR}/scratch-guest/gralloc_core /usr/bin/gralloc_test)
  set_tests_properties(gralloc_core PROPERTIES TIMEOUT 60 ENVIRONMENT "NX2P_EMU=${_gralloc_emu}")

  add_test(NAME gralloc_nodev COMMAND ${CMAKE_SOURCE_DIR}/tests/guest/run.sh
           $<TARGET_FILE:nx2run> ${NX2P_DISK}
           ${CMAKE_BINARY_DIR}/scratch-guest/gralloc_nodev /usr/bin/nx2gfx_nodev)
  set_tests_properties(gralloc_nodev PROPERTIES TIMEOUT 60 ENVIRONMENT "NX2P_EMU=${_gralloc_emu}")
endif()
