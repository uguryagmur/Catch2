#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  function(parallel_add_differential_test case_name)
    add_test(
      NAME "Parallel::Differential::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelDifferential.py"
        $<TARGET_FILE:ParallelFixtures>
        $<TARGET_FILE:SelfTest>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Differential::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_differential_test(Reporters)
  parallel_add_differential_test(EventDump)
  parallel_add_differential_test(ParallelOneIsSerial)
  parallel_add_differential_test(Repeated)
  parallel_add_differential_test(FilteredRandomOrder)
  parallel_add_differential_test(Orders)
  parallel_add_differential_test(RandomGenerators)
  parallel_add_differential_test(ShardUnion)
  parallel_add_differential_test(OptionsMatrix)
  parallel_add_differential_test(StdoutCaptureXml)
  parallel_add_differential_test(StdoutRawConsole)
  parallel_add_differential_test(MixedCapture)
  parallel_add_differential_test(ListingUnaffected)
  parallel_add_differential_test(SelfTestConsole)
  parallel_add_differential_test(SelfTestXml)
  parallel_add_differential_test(SelfTestJunit)
  parallel_add_differential_test(SelfTestJson)
  parallel_add_differential_test(SelfTestMulti)
endif()
