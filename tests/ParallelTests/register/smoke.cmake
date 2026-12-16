#              Copyright Catch2 Authors
# Distributed under the Boost Software License, Version 1.0.
#   (See accompanying file LICENSE.txt or copy at
#        https://www.boost.org/LICENSE_1_0.txt)
#
# SPDX-License-Identifier: BSL-1.0

if(CATCH_HAS_PARALLEL_PROCESS_BACKEND)
  function(parallel_add_smoke_test case_name)
    add_test(
      NAME "Parallel::Smoke::${case_name}"
      COMMAND
        Python3::Interpreter
        "${CATCH_DIR}/tests/TestScripts/testParallelSmoke.py"
        $<TARGET_FILE:ParallelFixtures>
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${case_name}"
    )
    set_tests_properties("Parallel::Smoke::${case_name}"
      PROPERTIES
        LABELS "uses-python;parallel"
        TIMEOUT 180
    )
  endfunction()

  parallel_add_smoke_test(Basic)
  parallel_add_smoke_test(Passing)
  parallel_add_smoke_test(ParallelOne)
  parallel_add_smoke_test(Abort)
  parallel_add_smoke_test(ListBeforeValidation)
endif()
