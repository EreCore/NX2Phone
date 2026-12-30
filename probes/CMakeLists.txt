# Project maintainer: EreCore (Dean Schroeder)
# NX2Phone-S0 (safe) and NX2Phone-S0X (ends the game on purpose).
#
# Every file belongs to one work package. New files of a package are found by
# their prefix, so nobody has to edit this list:
#   WP03  env_* mem_* map_* thread_* sd_*      WP04  gpu_*      WP06  crash_*
file(GLOB _wp03 CONFIGURE_DEPENDS env_*.c mem*.c map_*.c thread_*.c card_*.c sd_*.c)
file(GLOB _wp04 CONFIGURE_DEPENDS gpu_*.c)
file(GLOB _wp06 CONFIGURE_DEPENDS crash_*.c)

if(NX2P_TARGET STREQUAL "switch2")
  # entry.s first: its stubs are found through --wrap
  set(_early ${CMAKE_SOURCE_DIR}/early/entry.s ${CMAKE_SOURCE_DIR}/early/init.c ${CMAKE_SOURCE_DIR}/early/exit.c
             ${CMAKE_SOURCE_DIR}/early/post_mortem.c ${CMAKE_SOURCE_DIR}/early/erpt.c)
  set(_app ${CMAKE_CURRENT_SOURCE_DIR}/app_horizon.c)
else()
  set(_early ${CMAKE_SOURCE_DIR}/early/post_mortem.c ${CMAKE_SOURCE_DIR}/early/erpt.c)
  set(_app ${CMAKE_CURRENT_SOURCE_DIR}/app_sim.c)
endif()

set(NX2P_PROGRAM_PARTS ${_early} ${_app} ${CMAKE_CURRENT_SOURCE_DIR}/runner.c CACHE INTERNAL "")
function(nx2p_program name stage)   # also used by s1/
  add_executable(${name} ${NX2P_PROGRAM_PARTS} ${ARGN})
  target_compile_definitions(${name} PRIVATE NX2P_STAGE="${stage}" NX2P_FOLDER="${name}")
  if(name STREQUAL "NX2Phone-Dev")   # the developer's PC may connect to it (bridge/)
    target_compile_definitions(${name} PRIVATE NX2P_DEV=1)
    target_link_libraries(${name} nx2pbridge)
  elseif(name STREQUAL "NX2Phone")   # for whoever only wants to use it
    target_compile_definitions(${name} PRIVATE NX2P_RELEASE=1)
  endif()
  target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/probes ${CMAKE_SOURCE_DIR}/early ${CMAKE_SOURCE_DIR}/diag/src)
  target_link_libraries(${name} nx2host nx2diag nx2plog)
  if(NX2P_TARGET STREQUAL "switch2")
    target_link_options(${name} PRIVATE "-Wl,--wrap=__nx_dynamic" "-Wl,--wrap=__libnx_exception_entry"
                        "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${name}.map")
    if(NX2_OUNCEVK_DIR AND EXISTS "${NX2_OUNCEVK_DIR}/lib/libouncevk-gl.a")
      target_compile_definitions(${name} PRIVATE NX2_WITH_OUNCEVK_GL=1)
      target_include_directories(${name} PRIVATE "${NX2_OUNCEVK_DIR}/include")
    endif()
    string(TOLOWER ${stage} _s)
    if(name STREQUAL "NX2Phone")       # the two that are used; "S5" stays in their logs
      nx2p_nro(${name} "NX2Phone" icon.jpg ${NX2P_CHECK_SVC})
    elseif(name STREQUAL "NX2Phone-Dev")
      nx2p_nro(${name} "NX2Phone Dev" icon-dev.jpg ${NX2P_CHECK_SVC})
    else()
      nx2p_nro(${name} "NX2Phone ${stage}" icon-${_s}.jpg ${NX2P_CHECK_SVC})
    endif()
  endif()
endfunction()

nx2p_program(NX2Phone-S0 S0 main.c ${_wp03} ${_wp04})
# tries svcMapPhysicalMemory and pausing a thread on purpose
set(NX2P_CHECK_SVC --allow=2c,2d,32,33)
nx2p_program(NX2Phone-S0X S0X ${_wp06})
unset(NX2P_CHECK_SVC)
if(NOT NX2P_TARGET STREQUAL "switch2")
  add_test(NAME s0_run COMMAND NX2Phone-S0 ${CMAKE_CURRENT_BINARY_DIR}/scratch-s0)
  set_tests_properties(s0_run PROPERTIES TIMEOUT 600 ENVIRONMENT "NX2P_KEYS=+")
endif()
