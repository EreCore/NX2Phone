# SPDX-License-Identifier: GPL-2.0-or-later
# Parts of the stage that can be tested on their own.
# Project maintainer: EreCore (Dean Schroeder)
if(NX2P_TARGET STREQUAL "sim")
  add_executable(test_front test_front.c ${CMAKE_SOURCE_DIR}/stage/front.c)
  add_test(NAME stage_front COMMAND test_front)
  add_executable(test_again test_again.c ${CMAKE_SOURCE_DIR}/stage/again.c)
  add_test(NAME stage_again COMMAND test_again)
  add_executable(test_secret test_secret.c ${CMAKE_SOURCE_DIR}/stage/secret.c)
  add_test(NAME stage_secret COMMAND test_secret)
  add_executable(test_update test_update.c ${CMAKE_SOURCE_DIR}/stage/update.c)
  target_compile_definitions(test_update PRIVATE NX2P_DEV)
  target_link_libraries(test_update nx2kernel)
  add_test(NAME stage_update COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/update.sh $<TARGET_FILE:test_update> ${CMAKE_SOURCE_DIR}
           ${CMAKE_BINARY_DIR}/scratch-update ${CMAKE_CROSSCOMPILING_EMULATOR})
  set_tests_properties(stage_update PROPERTIES TIMEOUT 60)
endif()
