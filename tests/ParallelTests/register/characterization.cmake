#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  function(parallel_add_characterization_test case_name)
    add_test(
      NAME "Parallel::Characterization::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelCharacterization.py"
        $<TARGET_FILE:ParallelFixtures>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Characterization::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_characterization_test(ExitCodes)
  parallel_add_characterization_test(ListOrderEqualsExecutionOrder)
  parallel_add_characterization_test(Goldens)
  parallel_add_characterization_test(FatalSerial)
  parallel_add_characterization_test(ExceptionEscapesSerial)
endif()
