# SPDX-License-Identifier: GPL-2.0-or-later
# What the phone system's C library and linker ask of the memory management (WP20).
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  nx2p_guest(bionic_mremap mremap.c)
  nx2p_guest_test(bionic_mremap bionic_mremap)
  nx2p_guest(bionic_whole whole.c)
  nx2p_guest_test(bionic_whole bionic_whole)
  nx2p_guest(bionic_stack stack.c)
  nx2p_guest_test(bionic_stack bionic_stack)
  if(EXISTS "${CMAKE_SOURCE_DIR}/build-package/picture/root.000")
    add_test(NAME bionic_rights COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/rights.sh $<TARGET_FILE:nx2run> ${CMAKE_SOURCE_DIR}/build-package/picture
             ${CMAKE_BINARY_DIR}/scratch-rights)
    set_tests_properties(bionic_rights PROPERTIES TIMEOUT 110)
    if(EXISTS "${CMAKE_SOURCE_DIR}/build-access/qemu-plugin.h")   # tools/access/access.sh gets it
      add_test(NAME bionic_tags COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tags.sh ${CMAKE_SOURCE_DIR}/build-package/picture ${CMAKE_BINARY_DIR}/scratch-tags)
      set_tests_properties(bionic_tags PROPERTIES TIMEOUT 110)
    endif()
  endif()
endif()
