# SPDX-License-Identifier: GPL-2.0-or-later
# WP36 build & test suite for docked phone input (host unit, sim probe + real getevent, switch2 compile check).
# Project maintainer: EreCore (Dean Schroeder)

set(_wp36_root "${CMAKE_SOURCE_DIR}")

if(NX2P_TARGET STREQUAL "host")
  add_library(nx2_input_phone_host STATIC ${_wp36_root}/gfx/input_phone.c)
  target_include_directories(nx2_input_phone_host PUBLIC ${_wp36_root}/gfx)
  target_compile_options(nx2_input_phone_host PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(nx2_input_phone_host PUBLIC m)

  add_executable(test_input_phone_unit test_input_phone_unit.c)
  target_compile_options(test_input_phone_unit PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(test_input_phone_unit PRIVATE nx2_input_phone_host m)
  add_test(NAME input_phone_unit COMMAND test_input_phone_unit ${_wp36_root}/guest/input)
  set_tests_properties(input_phone_unit PROPERTIES TIMEOUT 30)

  add_executable(test_input_phone_unit_asan test_input_phone_unit.c ${_wp36_root}/gfx/input_phone.c)
  target_include_directories(test_input_phone_unit_asan PRIVATE ${_wp36_root}/gfx)
  target_compile_options(test_input_phone_unit_asan PRIVATE -O1 -g -fno-omit-frame-pointer
    -fsanitize=address,undefined -Wall -Wextra -Werror)
  target_link_options(test_input_phone_unit_asan PRIVATE -fsanitize=address,undefined)
  target_link_libraries(test_input_phone_unit_asan PRIVATE m)
  add_test(NAME input_phone_unit_asan COMMAND test_input_phone_unit_asan ${_wp36_root}/guest/input)
  set_tests_properties(input_phone_unit_asan PROPERTIES TIMEOUT 30
    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1")
endif()

if(NX2P_TARGET STREQUAL "sim" AND TARGET nx2run)
  nx2p_guest(nx2_input_probe ${_wp36_root}/guest/input/nx2_input_probe.c)

  add_executable(sim_input_runner sim_input_runner.c ${_wp36_root}/gfx/input_phone.c)
  target_include_directories(sim_input_runner PRIVATE ${_wp36_root}/gfx ${_wp36_root}/rt/tests)
  target_compile_options(sim_input_runner PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(sim_input_runner PRIVATE nx2rt m)

  string(REPLACE ";" " " _inp_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")

  add_test(NAME input_sim_probe COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run_input.sh
           $<TARGET_FILE:sim_input_runner> ${NX2P_DISK}
           ${CMAKE_BINARY_DIR}/scratch-guest/input_sim_probe
           probe ${_wp36_root}/guest/input)
  set_tests_properties(input_sim_probe PROPERTIES TIMEOUT 60
    ENVIRONMENT "NX2P_EMU=${_inp_emu}")

  set(_package_dir "${CMAKE_SOURCE_DIR}/external/package")
  if(EXISTS "${_package_dir}/system/bin/toolbox" AND
     EXISTS "${_package_dir}/apex/com.android.runtime/bin/linker64")
    add_test(NAME input_sim_getevent COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run_input.sh
             $<TARGET_FILE:sim_input_runner> ${NX2P_DISK}
             ${CMAKE_BINARY_DIR}/scratch-guest/input_sim_getevent
             getevent "${_package_dir}")
    set_tests_properties(input_sim_getevent PROPERTIES TIMEOUT 60
      ENVIRONMENT "NX2P_EMU=${_inp_emu}")
  else()
    message(STATUS "WP36: official package not found at ${_package_dir}, skipping input_sim_getevent")
  endif()
endif()

if(NX2P_TARGET STREQUAL "switch2" AND TARGET nx2kernel)
  # Strict Switch 2 compile verification of gfx/input_phone.c (including Horizon HID polling).
  add_library(nx2_input_phone_s2 STATIC ${_wp36_root}/gfx/input_phone.c)
  target_include_directories(nx2_input_phone_s2 PUBLIC ${_wp36_root}/gfx)
  target_compile_options(nx2_input_phone_s2 PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(nx2_input_phone_s2 PUBLIC nx2kernel nx2diag nx2host_api m)
endif()
