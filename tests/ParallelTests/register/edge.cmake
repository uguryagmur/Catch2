#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  add_executable(ParallelCustomMain
    ${PARALLEL_TESTS_DIR}/ParallelCustomMain.cpp
    ${PARALLEL_TESTS_DIR}/ParallelFixtureTests.cpp
  )
  target_link_libraries(ParallelCustomMain PRIVATE Catch2::Catch2)

  list(APPEND CATCH_TEST_TARGETS ParallelCustomMain)
  set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

  function(parallel_add_edge_test case_name)
    add_test(
      NAME "Parallel::Edge::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelEdgeCases.py"
        $<TARGET_FILE:ParallelFixtures>
        $<TARGET_FILE:ParallelCustomMain>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Edge::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_edge_test(ExitCodes)
  parallel_add_edge_test(AbortRejected)
  parallel_add_edge_test(ListingWithRejectedOptions)
  parallel_add_edge_test(GuardFile)
  parallel_add_edge_test(FdLimitClamp)
  parallel_add_edge_test(HelpAndIdentify)
  parallel_add_edge_test(ZeroTests)
  parallel_add_edge_test(FilenamesAsTagsWorkers)
  if(NOT CATCH_CONFIG_PARALLEL_THREADS)
    parallel_add_edge_test(ThreadsUnavailable)
  endif()
  parallel_add_edge_test(BazelEnv)
  parallel_add_edge_test(CustomMainArgv)
  parallel_add_edge_test(CustomMainProgrammatic)
  parallel_add_edge_test(CustomMainNoRun)
  parallel_add_edge_test(CustomMainHangBeforeRun)
  parallel_add_edge_test(CustomMainMismatch)
  parallel_add_edge_test(CustomMainSideEffect)

  set_tests_properties("Parallel::Edge::CustomMainHangBeforeRun"
    PROPERTIES RUN_SERIAL ON
  )
endif()
