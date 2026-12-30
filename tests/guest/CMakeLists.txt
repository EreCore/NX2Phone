# Guest programs on the runtime in the simulator.
# Project maintainer: EreCore (Dean Schroeder)
#
#   nx2p_guest(<name> <sources...>)       a static AArch64 program at /usr/bin/<name> of the test disk
#   nx2p_guest_test(<test> <name> [args] [STATUS <n>])
#                                         runs it on a copy of that disk; STATUS: the exit status that is right
# The global property NX2P_GUEST_TESTS lists all of them as test|status|program|arguments,
# for the program that runs the same tests on the console (tests/s1).
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  set(NX2P_DISK ${CMAKE_BINARY_DIR}/test-disk CACHE INTERNAL "")
  set_property(GLOBAL PROPERTY NX2P_GUESTS "")
  function(nx2p_guest name)
    add_executable(guest_${name} ${ARGN})
    target_compile_options(guest_${name} PRIVATE -fPIE -O2 -Wno-unused-result -Wno-error=unused-result)
    set_target_properties(guest_${name} PROPERTIES OUTPUT_NAME ${name} LINK_OPTIONS "-static-pie"
                          RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/guest-bin)
    target_link_libraries(guest_${name} PRIVATE pthread)
    set_property(GLOBAL APPEND PROPERTY NX2P_GUESTS guest_${name})
  endfunction()
  function(nx2p_guest_test test name)
    cmake_parse_arguments(PARSE_ARGV 2 A "" "STATUS" "")
    if(NOT DEFINED A_STATUS)
      set(A_STATUS 0)
    endif()
    string(REPLACE ";" " " _emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
    add_test(NAME ${test} COMMAND ${CMAKE_SOURCE_DIR}/tests/guest/run.sh $<TARGET_FILE:nx2run> ${NX2P_DISK}
             ${CMAKE_BINARY_DIR}/scratch-guest/${test} /usr/bin/${name} ${A_UNPARSED_ARGUMENTS})
    set_tests_properties(${test} PROPERTIES TIMEOUT 60 ENVIRONMENT "NX2P_EMU=${_emu};RUN_END=${A_STATUS}")
    string(REPLACE ";" " " _args "${A_UNPARSED_ARGUMENTS}")
    set_property(GLOBAL APPEND PROPERTY NX2P_GUEST_TESTS "${test}|${A_STATUS}|/usr/bin/${name}|${_args}")
  endfunction()

  nx2p_guest(sh sh.c)
  # the guests of NX2PC that need nothing but the kernel and the runtime
  foreach(g wake settime shmgrow mprotfork futex_signal suspendmask shmro shmexit pidfd meminfo forkprot stackattr shmparts shmsend sysvshm nomap
            besidecode detached procinfo thaw fuse twovfork)
    nx2p_guest(${g} ${CMAKE_SOURCE_DIR}/rt/tests/guest/${g}.c)
    nx2p_guest_test(guest_${g} ${g})
  endforeach()
  # these two end with a status of their own on purpose
  nx2p_guest(exitwait ${CMAKE_SOURCE_DIR}/rt/tests/guest/exitwait.c)
  nx2p_guest_test(guest_exitwait exitwait STATUS 3)
  nx2p_guest_test(guest_exitwait_abort exitwait abort STATUS 134)

  # the disk: made again when a guest changed
  function(nx2p_disk)
    get_property(_guests GLOBAL PROPERTY NX2P_GUESTS)
    # the list for NX2Phone-S1 (s1/): test|status|program|arguments|seconds|needs the GPU
    get_property(_tests GLOBAL PROPERTY NX2P_GUEST_TESTS)
    get_property(_gfx GLOBAL PROPERTY NX2P_GUEST_TESTS_GFX)
    set(_list "# made by tests/guest/CMakeLists.txt\n")
    set(_last "")
    foreach(t ${_tests})
      if(t MATCHES "init_selinux")
        continue()   # wants the policy of the official package, which stays on this PC
      elseif(t MATCHES "lifecycle|races|measure")   # what asks most of the kernel comes last
        string(APPEND _last "${t}|120|0\n")
      else()
        string(APPEND _list "${t}|60|0\n")
      endif()
    endforeach()
    foreach(t ${_gfx})
      string(APPEND _last "${t}|60|1\n")
    endforeach()
    file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/tests.txt CONTENT "${_list}${_last}")
    get_property(_texts GLOBAL PROPERTY NX2P_DISK_TEXTS)
    set(_files ${CMAKE_BINARY_DIR}/tests.txt ${_texts})
    foreach(g ${_guests})
      list(APPEND _files $<TARGET_FILE:${g}>)
    endforeach()
    add_custom_command(OUTPUT ${NX2P_DISK}/root.000
      COMMAND ${CMAKE_SOURCE_DIR}/tests/guest/build-disk.sh ${NX2P_DISK} ${_files}
      DEPENDS ${_guests} ${CMAKE_BINARY_DIR}/tests.txt ${CMAKE_SOURCE_DIR}/tests/guest/build-disk.sh ${CMAKE_SOURCE_DIR}/tools/images/disk.sh
      COMMAND_EXPAND_LISTS COMMENT "Test disk" VERBATIM)
    add_custom_target(test-disk ALL DEPENDS ${NX2P_DISK}/root.000)
  endfunction()
  cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL nx2p_disk)
endif()
