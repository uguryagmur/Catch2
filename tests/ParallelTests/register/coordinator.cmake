#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  add_executable(ParallelCoordinatorHarness
    ${PARALLEL_TESTS_DIR}/ParallelCoordinatorHarness.cpp
    ${PARALLEL_TESTS_DIR}/ParallelFixtureTests.cpp
    ${PARALLEL_TESTS_DIR}/ParallelEventDumpListener.cpp
  )
  target_link_libraries(ParallelCoordinatorHarness PRIVATE Catch2::Catch2)

  list(APPEND CATCH_TEST_TARGETS ParallelCoordinatorHarness)
  set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

  function(parallel_add_coordinator_test case_name)
    add_test(
      NAME "Parallel::Coordinator::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelCoordinator.py"
        $<TARGET_FILE:ParallelCoordinatorHarness>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Coordinator::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_coordinator_test(Basic)
  parallel_add_coordinator_test(Passing)
  parallel_add_coordinator_test(MoreWorkersThanTests)
  parallel_add_coordinator_test(Stdout)
  parallel_add_coordinator_test(Crash)
  parallel_add_coordinator_test(CrashSynthetic)
  parallel_add_coordinator_test(Timeout)
  parallel_add_coordinator_test(WorkerDeathWithForkedChild)
  parallel_add_coordinator_test(HelloDeadline)
  parallel_add_coordinator_test(NoHandshake)

  set_tests_properties(
    "Parallel::Coordinator::Timeout"
    "Parallel::Coordinator::WorkerDeathWithForkedChild"
    "Parallel::Coordinator::HelloDeadline"
    PROPERTIES RUN_SERIAL ON
  )
endif()
