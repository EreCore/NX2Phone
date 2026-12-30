# SPDX-License-Identifier: GPL-2.0-or-later
# Binder without MMU: guest programs on the runtime, in the simulator and in S1 on the console.
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  foreach(t fs ipc objects features errors lifecycle fork)
    if(t STREQUAL "fs")
      nx2p_guest(binder_${t} test_binderfs.c)
    else()
      nx2p_guest(binder_${t} test_${t}.c)
    endif()
    nx2p_guest_test(binder_${t} binder_${t})
  endforeach()
  # 60 processes with a receive buffer of 1 MiB each
  set_property(TEST binder_lifecycle APPEND PROPERTY ENVIRONMENT "NX2RUN_KERNEL_MB=512")
endif()
