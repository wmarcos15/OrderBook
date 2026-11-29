add_library(bench_harness STATIC
    replay_format.cpp
)

target_include_directories(bench_harness
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(bench_harness PUBLIC cxx_std_20)

target_compile_options(bench_harness PRIVATE -Wall -Wextra)

add_executable(bench_harness_tests
    tests/rng_test.cpp
    tests/alias_test.cpp
    tests/replay_format_test.cpp
    tests/platform_test.cpp
)

target_link_libraries(bench_harness_tests
    PRIVATE
    bench_harness
    GTest::gtest_main
)

include(GoogleTest)
gtest_discover_tests(bench_harness_tests TEST_PREFIX harness.)
