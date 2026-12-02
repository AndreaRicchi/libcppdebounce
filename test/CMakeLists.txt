cmake_minimum_required(VERSION 3.14)

project(cppdebounceTests CXX)

include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest/
  GIT_TAG release-1.12.1)
# For Windows: Prevent overriding the parent project's compiler/linker settings
set(gtest_force_shared_crt
    ON
    CACHE BOOL "" FORCE)
# GoogleTest is a test-only dependency: keep it out of this project's install
set(INSTALL_GTEST
    OFF
    CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../cmake")
include(project-is-top-level)
include(folders)
include(GoogleTest)

if(PROJECT_IS_TOP_LEVEL)
  find_package(cppdebounce REQUIRED)
endif()
add_custom_target(run-tests)

# Seconds before ctest kills a test: a deadlock must fail, not hang the run
set(test_timeout 60)

function(add_gtest NAME)
  add_executable("${NAME}" "${NAME}.cpp")
  target_link_libraries("${NAME}" PRIVATE cppdebounce::cppdebounce
                                          GTest::gtest_main)
  target_compile_features("${NAME}" PRIVATE cxx_std_17)
  add_custom_target(
    "run_${NAME}"
    COMMAND "${NAME}"
    VERBATIM)
  add_dependencies("run_${NAME}" "${NAME}")
  add_dependencies(run-tests "run_${NAME}")
  gtest_discover_tests(
    "${NAME}"
    PROPERTIES
    TIMEOUT ${test_timeout})
endfunction()

add_gtest(throttle_test)
add_gtest(debounce_test)
add_gtest(scheduler_test)

# Plain executable: exits with operations still pending. Fails on a crash or a
# sanitizer report during static destruction.
add_executable(exit_with_pending_test exit_with_pending_test.cpp)
target_link_libraries(exit_with_pending_test PRIVATE cppdebounce::cppdebounce)
target_compile_features(exit_with_pending_test PRIVATE cxx_std_17)
add_test(NAME exit_with_pending_test COMMAND exit_with_pending_test)
set_tests_properties(exit_with_pending_test PROPERTIES TIMEOUT ${test_timeout})

add_folders(Test)
