# SPDX-License-Identifier: GPL-2.0-or-later
# NX2Phone
# Project maintainer: EreCore (Dean Schroeder)
#
#   tools/build/build.sh host|sim|switch2|all
#
cmake_minimum_required(VERSION 3.25)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" NX2P_VERSION)
string(STRIP "${NX2P_VERSION}" NX2P_VERSION)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "")
endif()
project(NX2Phone VERSION ${NX2P_VERSION} LANGUAGES C ASM)

set(NX2P_TARGET "host" CACHE STRING "host: the PC, sim: AArch64 under QEMU with Horizon's rules, switch2: the console")
set_property(CACHE NX2P_TARGET PROPERTY STRINGS host sim switch2)
if(NOT NX2P_TARGET MATCHES "^(host|sim|switch2)$")
  message(FATAL_ERROR "NX2P_TARGET must be host, sim or switch2")
endif()
# the parts taken over from NX2PC ask for these names
set(NX2_TARGET ${NX2P_TARGET})
set(NX2_PROFILE "release")
set(NX2_OUNCEVK_DIR "${CMAKE_SOURCE_DIR}/external/ouncevk-20261123.1" CACHE PATH "OpenGL ES and Vulkan for the Switch 2")

# The same source gives the same file: the time is the commit's.
execute_process(COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse --short=8 HEAD
                OUTPUT_VARIABLE NX2P_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND ${CMAKE_COMMAND} -E env TZ=UTC0 git -C "${CMAKE_CURRENT_SOURCE_DIR}" log -1 --date=format-local:%Y-%m-%dT%H:%M:%SZ --format=%cd
                OUTPUT_VARIABLE NX2P_BUILD_TIME OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}" status --porcelain --untracked-files=normal
                OUTPUT_VARIABLE _dirty OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT NX2P_COMMIT)
  set(NX2P_COMMIT "nogit")
endif()
if(_dirty)
  set(NX2P_COMMIT "${NX2P_COMMIT}-dirty")
endif()
message(STATUS "NX2Phone ${NX2P_VERSION}+${NX2P_COMMIT} (${NX2P_BUILD_TIME}) for ${NX2P_TARGET}")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# frame pointers: the crash report follows them. An ignored result is an error.
add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -fno-omit-frame-pointer
                    $<$<COMPILE_LANGUAGE:C>:-Wformat=2> $<$<COMPILE_LANGUAGE:C>:-Werror=format>
                    $<$<COMPILE_LANGUAGE:C>:-Werror=unused-result> $<$<COMPILE_LANGUAGE:C>:-Werror=implicit-function-declaration>
                    $<$<COMPILE_LANGUAGE:C>:-Werror=return-type> $<$<COMPILE_LANGUAGE:C>:-Wno-error=format-truncation>
                    $<$<COMPILE_LANGUAGE:C>:-Wno-error=format-overflow> $<$<COMPILE_LANGUAGE:C>:-Wno-error=format-nonliteral>)
add_compile_definitions(NX2P_VERSION="${NX2P_VERSION}" NX2_VERSION="${NX2P_VERSION}" NX2_BUILD_ID="${NX2P_VERSION}")
configure_file(common/nx2p_commit.h.in "${CMAKE_BINARY_DIR}/made/nx2p_commit.h" @ONLY)
include_directories("${CMAKE_BINARY_DIR}/made" common)
if(NX2P_TARGET STREQUAL "sim")
  add_compile_definitions(NX2_SIM=1)
  add_link_options(-static)
elseif(NX2P_TARGET STREQUAL "switch2")
  add_compile_definitions(NX2_SWITCH2=1)
  # no build paths in the file: a fresh folder gives the same NRO
  add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}=." "-ffile-prefix-map=${CMAKE_BINARY_DIR}=./build")
endif()

# A program of the console: checks that neither the PC nor QEMU can make, then
# the NRO. A failing check removes the NRO, so no stale file gets copied.
function(nx2p_nro name title icon)
  add_custom_command(TARGET ${name} POST_BUILD
    COMMAND python3 "${CMAKE_SOURCE_DIR}/tools/normalize-sdk-paths.py" "$<TARGET_FILE:${name}>"
    COMMAND sh -c "python3 '${CMAKE_SOURCE_DIR}/tools/check-elf.py' '$<TARGET_FILE:${name}>' && python3 '${CMAKE_SOURCE_DIR}/tools/check-svc.py' ${ARGN} '$<TARGET_FILE:${name}>' || { rm -f '$<TARGET_FILE_DIR:${name}>/${name}.nro'; exit 1; }"
    VERBATIM)
  nx_generate_nacp(${name}.nacp NAME "${title}" AUTHOR "EreCore (Dean Schroeder)" VERSION "${NX2P_VERSION}")
  nx_create_nro(${name} NACP ${name}.nacp ICON ${CMAKE_SOURCE_DIR}/assets/${icon})
endfunction()

enable_testing()
# Tests with OpenGL name Mesa's driver, otherwise a PC with another vendor's card
# tests that card.
set(NX2P_MESA "NX2P_MESA=default")
if(EXISTS /usr/share/glvnd/egl_vendor.d/50_mesa.json)
  set(NX2P_MESA "__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json")
endif()
add_subdirectory(diag)
add_subdirectory(host)
if(NOT NX2P_TARGET STREQUAL "host")
  add_subdirectory(bridge)
endif()
add_subdirectory(probes)

# The kernel and what runs on it, as soon as tools/kernel/kernel.sh has
# built the kernel. Stage 0 does not need it.
set(NX2P_KERNEL_TREE "${CMAKE_SOURCE_DIR}/kernel-tree" CACHE PATH "tree of tools/kernel/kernel.sh")
if(NOT NX2P_TARGET STREQUAL "host" AND NOT EXISTS "${NX2P_KERNEL_TREE}/install/lib/lkl.o")
  message(STATUS "No kernel in ${NX2P_KERNEL_TREE}: only stage 0 is built")
else()
  if(NOT NX2P_TARGET STREQUAL "host")
    add_subdirectory(kernel)
  endif()
  add_subdirectory(rt)
  add_subdirectory(term)
  add_subdirectory(gfx)
  add_subdirectory(s1)
  add_subdirectory(s3)
endif()
# each package brings its own: tests/<package>/CMakeLists.txt
file(GLOB _tests CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} tests/*/CMakeLists.txt)
list(REMOVE_ITEM _tests tests/guest/CMakeLists.txt)   # first: it has the functions for guest programs
foreach(t tests/guest/CMakeLists.txt ${_tests})
  get_filename_component(d ${t} DIRECTORY)
  add_subdirectory(${d})
endforeach()
