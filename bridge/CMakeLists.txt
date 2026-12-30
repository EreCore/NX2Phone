# SPDX-License-Identifier: GPL-2.0-or-later
# The developer's way in over the local network (bridge.h). Only the dev version links it.
# Project maintainer: EreCore (Dean Schroeder)
#
# TLS is mbedTLS 2.28.10: the toolchain's library for the console, the same
# version from its source for the simulator.
add_library(nx2pbridge STATIC bridge.c)
target_include_directories(nx2pbridge PUBLIC .)
target_link_libraries(nx2pbridge PUBLIC nx2plog nx2host_api)
if(NX2P_TARGET STREQUAL "switch2")
  set(_portlibs "$ENV{DEVKITPRO}/portlibs/switch")
  target_include_directories(nx2pbridge PRIVATE "${_portlibs}/include")
  target_link_libraries(nx2pbridge PUBLIC "${_portlibs}/lib/libmbedtls.a" "${_portlibs}/lib/libmbedx509.a" "${_portlibs}/lib/libmbedcrypto.a")
else()
  set(NX2P_MBEDTLS "${CMAKE_SOURCE_DIR}/external/tools/mbedtls-2.28" CACHE PATH "mbedTLS 2.28.10, library/ and include/")
  file(GLOB _mbedtls "${NX2P_MBEDTLS}/library/*.c")
  add_library(nx2pmbedtls STATIC ${_mbedtls})
  target_include_directories(nx2pmbedtls PUBLIC "${NX2P_MBEDTLS}/include")
  target_compile_options(nx2pmbedtls PRIVATE -w)
  target_link_libraries(nx2pbridge PUBLIC nx2pmbedtls)
  add_executable(test_bridge test_bridge.c)
  target_link_libraries(test_bridge nx2pbridge nx2host)
  add_test(NAME bridge COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_bridge.py ${CMAKE_CURRENT_BINARY_DIR}/scratch-bridge
           ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:test_bridge>)
  set_tests_properties(bridge PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endif()
