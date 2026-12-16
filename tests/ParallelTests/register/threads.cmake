#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

find_package(Threads)

if(TARGET Threads::Threads)
  function(parallel_configure_thread_target target)
    target_link_libraries(${target} PRIVATE
      Catch2_buildall_interface
      Threads::Threads
    )
    if(NOT CATCH_CONFIG_THREAD_SAFE_ASSERTIONS)
      target_compile_definitions(${target} PRIVATE
        CATCH_CONFIG_THREAD_SAFE_ASSERTIONS)
    endif()
    if(NOT CATCH_CONFIG_PARALLEL_THREADS)
      target_compile_definitions(${target} PRIVATE
        CATCH_CONFIG_PARALLEL_THREADS)
    endif()
  endfunction()

  add_executable(ParallelThreadsFixtures
    ${PARALLEL_TESTS_DIR}/ParallelFixtureTests.cpp
    ${PARALLEL_TESTS_DIR}/ParallelEventDumpListener.cpp
  )
  parallel_configure_thread_target(ParallelThreadsFixtures)

  list(APPEND CATCH_TEST_TARGETS ParallelThreadsFixtures)
  set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

  # ThreadSafetyTests is built by tests/ExtraTests, which is enabled whenever
  # these parallel extra tests are registered.
  function(parallel_add_thread_test case_name)
    add_test(
      NAME "Parallel::Threads::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelThreads.py"
        $<TARGET_FILE:ParallelThreadsFixtures>
        $<TARGET_FILE:ThreadSafetyTests>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Threads::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_thread_test(DifferentialConsole)
  parallel_add_thread_test(DifferentialCompact)
  parallel_add_thread_test(DifferentialTap)
  parallel_add_thread_test(DifferentialAutomake)
  parallel_add_thread_test(EventDump)
  parallel_add_thread_test(RandomGenerators)
  parallel_add_thread_test(AutoPicksThreads)
  parallel_add_thread_test(ExplicitThreadsWithCaptureFails)
  parallel_add_thread_test(ExplicitThreadsWithTimeoutFails)
  parallel_add_thread_test(ReplayThrowJoinsThreads)
  # The remaining cases exercise the process backend or a POSIX crash
  # fixture, which do not exist outside Linux and macOS.
  if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
    parallel_add_thread_test(AutoFallsBackToProcessesForCapture)
    parallel_add_thread_test(AutoFallsBackToProcessesForTimeout)
    parallel_add_thread_test(CrashTerminatesRun)
    parallel_add_thread_test(X94StyleNeedsProcesses)
    if(CATCH_CONFIG_THREAD_SAFE_ASSERTIONS AND CATCH_CONFIG_PARALLEL_THREADS)
      parallel_add_thread_test(InterruptSigint)
      parallel_add_thread_test(InterruptSigterm)
    endif()
  endif()
endif()
