#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  add_executable(ParallelLoopbackHarness
    ${PARALLEL_TESTS_DIR}/ParallelLoopbackHarness.cpp
    ${PARALLEL_TESTS_DIR}/ParallelFixtureTests.cpp
    ${PARALLEL_TESTS_DIR}/ParallelEventDumpListener.cpp
  )
  target_link_libraries(ParallelLoopbackHarness PRIVATE Catch2::Catch2)

  list(APPEND CATCH_TEST_TARGETS ParallelLoopbackHarness)
  set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

  function(parallel_add_loopback_test case_name)
    add_test(
      NAME "Parallel::Loopback::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelLoopback.py"
        $<TARGET_FILE:ParallelLoopbackHarness>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Loopback::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_loopback_test(console)
  parallel_add_loopback_test(compact)
  parallel_add_loopback_test(xml)
  parallel_add_loopback_test(junit)
  parallel_add_loopback_test(sonarqube)
  parallel_add_loopback_test(tap)
  parallel_add_loopback_test(teamcity)
  parallel_add_loopback_test(automake)
  parallel_add_loopback_test(json)
  parallel_add_loopback_test(multi)
  parallel_add_loopback_test(EventDump)
endif()
