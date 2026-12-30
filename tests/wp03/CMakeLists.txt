# SPDX-License-Identifier: GPL-2.0-or-later
# Exercise the portable WP03 algorithms on the PC and AArch64 simulator.
# Project maintainer: EreCore (Dean Schroeder)
cmake_minimum_required(VERSION 3.25)
if(CMAKE_CURRENT_LIST_DIR STREQUAL CMAKE_SOURCE_DIR)
	project(WP03Tests LANGUAGES C)
	enable_testing()
	add_compile_options(-Wall -Wextra -Werror)
endif()
if(NX2P_TARGET STREQUAL "switch2")
	return()
endif()

set(probes "${CMAKE_CURRENT_LIST_DIR}/../../probes")
add_executable(test_wp03 "${CMAKE_CURRENT_LIST_DIR}/test_wp03.c"
	"${probes}/env_sha256.c" "${probes}/env_manifest.c" "${probes}/mem_gaps.c")
target_compile_features(test_wp03 PRIVATE c_std_11)
target_include_directories(test_wp03 PRIVATE "${probes}")
if(CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
	target_link_options(test_wp03 PRIVATE -static)
endif()
foreach(part IN ITEMS sha256 manifest percentiles gaps)
	add_test(NAME wp03_${part} COMMAND test_wp03 ${part})
endforeach()

if(TARGET nx2host AND TARGET nx2plog)
	add_executable(test_wp03_exit "${CMAKE_CURRENT_LIST_DIR}/test_exit.c"
		"${probes}/runner.c" "${probes}/memory_list.c" "${probes}/mem_gaps.c" "${probes}/mem_proc.c"
		"${probes}/mem_low.c" "${probes}/map_image.c" "${probes}/map_many.c" "${probes}/thread_list.c"
		"${probes}/thread_regs.c" "${probes}/card_list.c" "${probes}/sd_io.c")
	target_include_directories(test_wp03_exit PRIVATE "${probes}")
	target_compile_definitions(test_wp03_exit PRIVATE NX2P_STAGE="S0")
	target_link_libraries(test_wp03_exit PRIVATE nx2host nx2diag nx2plog)
	add_test(NAME wp03_exit COMMAND test_wp03_exit "${CMAKE_CURRENT_BINARY_DIR}/scratch-wp03-exit")
	set_tests_properties(wp03_exit PROPERTIES TIMEOUT 55 ENVIRONMENT "NX2SIM_PROFILE=mkw")
endif()

# s0_run verifies the actual binary. The installed NRO gets its manifest from packaging.
if(TARGET NX2Phone-S0)
	set(WP03_S0 "$<TARGET_FILE:NX2Phone-S0>")
endif()
if(WP03_S0)
	add_custom_target(wp03_test_manifest ALL
		COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${WP03_S0}" -P "${CMAKE_CURRENT_LIST_DIR}/manifest.cmake"
		VERBATIM)
endif()
