# SPDX-License-Identifier: GPL-2.0-or-later
# The evaluator reads logs that the programs of this build write.
# Project maintainer: EreCore (Dean Schroeder)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(NX2P_TARGET STREQUAL "host" AND Python3_FOUND AND CMAKE_BINARY_DIR STREQUAL "${CMAKE_SOURCE_DIR}/build-host")
  add_test(NAME analyzer COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/analyze/test_analyze.py)
  set_tests_properties(analyzer PROPERTIES TIMEOUT 120)
endif()
