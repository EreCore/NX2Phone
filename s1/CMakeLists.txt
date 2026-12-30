# SPDX-License-Identifier: GPL-2.0-or-later
# NX2Phone-S1: the kernel and everything it runs, tested by itself on the console.
# Project maintainer: EreCore (Dean Schroeder)
if(TARGET nx2gfx)
  set(_p ${CMAKE_SOURCE_DIR}/probes)
  nx2p_program(NX2Phone-S1 S1 ${CMAKE_SOURCE_DIR}/stage/stage.c ${CMAKE_SOURCE_DIR}/stage/apps.c ${CMAKE_CURRENT_SOURCE_DIR}/main.c ${CMAKE_CURRENT_SOURCE_DIR}/tests.c
               ${_p}/thread_list.c ${_p}/thread_regs.c ${_p}/gpu_list.c ${_p}/gpu_m8.c ${_p}/gpu_share.c ${_p}/gpu_bench.c ${_p}/gpu_util.c)
  target_include_directories(NX2Phone-S1 PRIVATE ${CMAKE_SOURCE_DIR}/stage ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(NX2Phone-S1 nx2gfx nx2rt nx2kernel)
endif()
