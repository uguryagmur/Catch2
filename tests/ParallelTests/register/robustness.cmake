#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  add_executable(ParallelManyTests
    ${PARALLEL_TESTS_DIR}/ParallelManyTests.cpp
  )
  target_link_libraries(ParallelManyTests PRIVATE Catch2::Catch2WithMain)

  list(APPEND CATCH_TEST_TARGETS ParallelManyTests)
  set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

  function(parallel_add_robustness_test case_name)
    add_test(
      NAME "Parallel::Robustness::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelRobustness.py"
        $<TARGET_FILE:ParallelFixtures>
        $<TARGET_FILE:ParallelManyTests>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Robustness::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  set(robustness_cases
    CrashRealRecord
    CrashSynthetic
    CrashSeries
    Timeout
    TimeoutKillsGrandchild
    HugeOutput
    OutputLimitRaw
    OutputLimitCaptured
    CrashForkHoldsChannel
    InterruptIgnored
    ManyTests
    Speedup
    InterruptKillsWorkers
    InterruptSignals
    SecondInterrupt
    SigpipeOutput
    OrphanDetection
    BenchmarkZeroVariance
    EnvHygiene
    NoShellMetacharPath
    ExceptionEscapes
  )
  foreach(case_name IN LISTS robustness_cases)
    parallel_add_robustness_test(${case_name})
  endforeach()

  set_tests_properties(
    "Parallel::Robustness::Timeout"
    "Parallel::Robustness::TimeoutKillsGrandchild"
    "Parallel::Robustness::HugeOutput"
    "Parallel::Robustness::OutputLimitRaw"
    "Parallel::Robustness::OutputLimitCaptured"
    "Parallel::Robustness::CrashForkHoldsChannel"
    "Parallel::Robustness::InterruptIgnored"
    "Parallel::Robustness::ManyTests"
    "Parallel::Robustness::Speedup"
    "Parallel::Robustness::InterruptKillsWorkers"
    "Parallel::Robustness::InterruptSignals"
    "Parallel::Robustness::SecondInterrupt"
    "Parallel::Robustness::SigpipeOutput"
    PROPERTIES RUN_SERIAL ON
  )

  set_tests_properties(
    "Parallel::Robustness::HugeOutput"
    "Parallel::Robustness::OutputLimitRaw"
    "Parallel::Robustness::OutputLimitCaptured"
    PROPERTIES
      TIMEOUT 300
      LABELS "uses-python;parallel;huge"
  )
endif()
