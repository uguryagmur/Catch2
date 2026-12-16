set(PARALLEL_TESTS_DIR ${CMAKE_CURRENT_LIST_DIR})

# Must match CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES in
# src/catch2/internal/catch_parallel_process.hpp.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set(CATCH_HAS_PARALLEL_PROCESS_BACKEND ON)
else()
  set(CATCH_HAS_PARALLEL_PROCESS_BACKEND OFF)
endif()

add_executable(ParallelFixtures
  ${PARALLEL_TESTS_DIR}/ParallelFixtureTests.cpp
  ${PARALLEL_TESTS_DIR}/ParallelEventDumpListener.cpp
)
target_link_libraries(ParallelFixtures PRIVATE Catch2::Catch2WithMain)

list(APPEND CATCH_TEST_TARGETS ParallelFixtures)
set(CATCH_TEST_TARGETS ${CATCH_TEST_TARGETS} PARENT_SCOPE)

include(register/smoke.cmake)

if(CATCH_BUILD_EXTRA_TESTS)
  include(register/characterization.cmake)
  include(register/loopback.cmake)
  include(register/coordinator.cmake)
  include(register/differential.cmake)
  include(register/robustness.cmake)
  include(register/protocol.cmake)
  include(register/edge.cmake)
  include(register/platformstub.cmake)
  include(register/threads.cmake)
endif()
