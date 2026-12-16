#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  add_executable(ParallelFixturesForcedStub
    ${PARALLEL_TESTS_DIR}/ParallelFixtureTests.cpp
  )
  target_link_libraries(ParallelFixturesForcedStub PRIVATE Catch2_buildall_interface)
  target_compile_definitions(ParallelFixturesForcedStub
    PRIVATE CATCH_INTERNAL_CONFIG_PARALLEL_FORCE_NO_PROCESSES
  )

  list(APPEND CATCH_TEST_TARGETS ParallelFixturesForcedStub)
  set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

  add_test(
    NAME "Parallel::Unsupported::ForcedStub"
    COMMAND
      Python3::Interpreter
      "${CATCH_DIR}/tests/TestScripts/testParallelEdgeCases.py"
      $<TARGET_FILE:ParallelFixturesForcedStub>
      "${CMAKE_CURRENT_BINARY_DIR}"
      "ForcedStub"
  )
  set_tests_properties("Parallel::Unsupported::ForcedStub"
    PROPERTIES
      LABELS "uses-python;parallel"
      TIMEOUT 180
  )
endif()

if(WIN32)
  add_test(
    NAME "Parallel::Unsupported::Native"
    COMMAND
      $<TARGET_FILE:ParallelFixtures>
      "[passing]"
      --parallel 2
      --parallel-mode processes
  )
  set_tests_properties("Parallel::Unsupported::Native"
    PROPERTIES
      LABELS "parallel"
      PASS_REGULAR_EXPRESSION "not supported on this platform"
      TIMEOUT 60
  )
endif()
