# SPDX-License-Identifier: GPL-2.0-or-later
# Guests that only S1 needs, and S1 itself in the simulator.
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  nx2p_guest(s1_measure measure.c)
  nx2p_guest_test(s1_measure s1_measure)
  nx2p_guest(s1_picture picture.c)
  set_property(GLOBAL APPEND PROPERTY NX2P_GUEST_TESTS_GFX "s1_picture|0|/usr/bin/s1_picture|")
  set_property(GLOBAL APPEND PROPERTY NX2P_DISK_TEXTS ${CMAKE_CURRENT_SOURCE_DIR}/short.txt)
  string(REPLACE ";" " " _emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
  add_test(NAME s1_all COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run.sh $<TARGET_FILE:NX2Phone-S1> ${NX2P_DISK} ${CMAKE_BINARY_DIR}/scratch-s1/all)
  add_test(NAME s1_crash COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run.sh $<TARGET_FILE:NX2Phone-S1> ${NX2P_DISK} ${CMAKE_BINARY_DIR}/scratch-s1/crash
           guest_shmro /etc/nx2phone/short.txt)
  set_tests_properties(s1_all s1_crash PROPERTIES TIMEOUT 200 ENVIRONMENT "NX2P_EMU=${_emu}")
endif()
