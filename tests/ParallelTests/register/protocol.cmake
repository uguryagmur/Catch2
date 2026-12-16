#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  add_executable(ParallelMaliciousTests
    ${PARALLEL_TESTS_DIR}/ParallelMaliciousTests.cpp
  )
  target_link_libraries(ParallelMaliciousTests PRIVATE Catch2::Catch2WithMain)

  list(APPEND CATCH_TEST_TARGETS ParallelMaliciousTests)
  set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

  function(parallel_add_protocol_test case_name)
    add_test(
      NAME "Parallel::Protocol::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelProtocolAbuse.py"
        $<TARGET_FILE:ParallelMaliciousTests>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Protocol::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_protocol_test(GarbageHeader)
  parallel_add_protocol_test(BadLength)
  parallel_add_protocol_test(VersionTwo)
  parallel_add_protocol_test(ReservedNonzero)
  parallel_add_protocol_test(TruncatedPayloadExit)
  parallel_add_protocol_test(ForgedTestEnd)
  parallel_add_protocol_test(UnbalancedSectionEnded)
  parallel_add_protocol_test(WrongDirectionWelcome)
  parallel_add_protocol_test(HugeLogicalMessage)
  parallel_add_protocol_test(ClosedChannel)

  set_tests_properties(
    "Parallel::Protocol::HugeLogicalMessage"
    PROPERTIES RUN_SERIAL ON
  )
endif()
