# SPDX-License-Identifier: GPL-2.0-or-later
# Bad pointers and memory that goes away under a system call (WP15).
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  nx2p_guest(pointer_faults faults.c)
  nx2p_guest_test(pointer_faults pointer_faults)
  nx2p_guest(pointer_paths paths.c)
  nx2p_guest_test(pointer_paths pointer_paths)
  nx2p_guest(pointer_races races.c)
  nx2p_guest_test(pointer_races pointer_races 5)
  string(REPLACE ";" " " _emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
  add_test(NAME pointer_like_linux COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/compare.sh ${CMAKE_SOURCE_DIR}/tests/guest/run.sh
           $<TARGET_FILE:nx2run> ${NX2P_DISK} ${CMAKE_BINARY_DIR}/scratch-guest/pointer_like_linux ${CMAKE_CURRENT_SOURCE_DIR}/faults.c
           /usr/bin/pointer_faults)
  set_tests_properties(pointer_like_linux PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 ENVIRONMENT "NX2P_EMU=${_emu}")
endif()
