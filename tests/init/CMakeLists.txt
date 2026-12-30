# The start-up of the phone system, call by call: what init and the process
# start ask of kernel and runtime. Guest programs, see tests/guest.
# Project maintainer: EreCore (Dean Schroeder)
#
# --known=<gap,...> names what is known to be missing.
# Such a step is printed as GAP and does not fail the test.
if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  nx2p_guest(init_ns ns.c)
  nx2p_guest_test(init_ns init_ns)
  nx2p_guest(init_pid1 pid1.c)
  nx2p_guest_test(init_pid1 init_pid1)
  nx2p_guest(init_service service.c)
  nx2p_guest_test(init_service init_service)

  # with files made from the unpacked package, if it is on this PC
  set(NX2P_PACKAGE "${CMAKE_SOURCE_DIR}/external/package" CACHE PATH "the unpacked official package (tools/disk)")
  if(EXISTS ${NX2P_PACKAGE}/system/etc/selinux/plat_sepolicy.cil)
    set(_pol ${CMAKE_BINARY_DIR}/policy/precompiled_sepolicy)
    add_custom_command(OUTPUT ${_pol}
      COMMAND ${CMAKE_SOURCE_DIR}/os/init/policy/build.py ${CMAKE_BINARY_DIR}/policy --package ${NX2P_PACKAGE}
      DEPENDS ${CMAKE_SOURCE_DIR}/os/init/policy/build.py ${CMAKE_SOURCE_DIR}/os/init/policy/services.tsv
              ${CMAKE_SOURCE_DIR}/os/init/package_program.sh VERBATIM)
    add_custom_target(init_policy ALL DEPENDS ${_pol})
    nx2p_guest(init_selinux selinux.c)
    nx2p_guest_test(init_selinux init_selinux --known=status-page)
    set_property(TEST init_selinux APPEND PROPERTY ENVIRONMENT "NX2RUN_COPY=${_pol}=/etc/policy")
    # the start script itself, with the core services (tools/disk/core_disk.sh)
    if(EXISTS "${CMAKE_SOURCE_DIR}/build-package/core/root.000")
      add_test(NAME s4_core COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/core.sh $<TARGET_FILE:nx2run> ${CMAKE_SOURCE_DIR}/build-package/core ${CMAKE_BINARY_DIR}/scratch-kern)
      set_tests_properties(s4_core PROPERTIES TIMEOUT 90)
    endif()
  else()
    message(STATUS "No unpacked package in ${NX2P_PACKAGE}: init_selinux is not built")
  endif()
endif()
