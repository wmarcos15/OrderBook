add_library(bench_driver_core STATIC
    input.cpp
    output.cpp
    latency_stats.cpp
)

target_include_directories(bench_driver_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(bench_driver_core PUBLIC bench_harness)

target_compile_options(bench_driver_core PRIVATE -Wall -Wextra)

# The counting operator new is in the executable, so a library loaded with dlopen allocates through it
add_executable(orderbook_bench
    main.cpp
    alloc_count.cpp
)

target_link_libraries(orderbook_bench
    PRIVATE
    bench_driver_core
    ${CMAKE_DL_LIBS}
)

target_compile_options(orderbook_bench PRIVATE -Wall -Wextra)

set_target_properties(orderbook_bench PROPERTIES ENABLE_EXPORTS ON)

# A library that stands in for a tag library, to test the driver without the real ones
add_library(bench_fake_lib MODULE tests/fake_lib.cpp)

target_include_directories(bench_fake_lib PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../harness)

set_target_properties(bench_fake_lib PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    PREFIX ""
)

target_compile_options(bench_fake_lib PRIVATE -Wall -Wextra)

add_executable(bench_driver_tests
    tests/input_test.cpp
    tests/output_test.cpp
    tests/latency_stats_test.cpp
    tests/cli_test.cpp
)

target_link_libraries(bench_driver_tests
    PRIVATE
    bench_driver_core
    GTest::gtest_main
)

target_compile_definitions(bench_driver_tests
    PRIVATE
    DRIVER_PATH="$<TARGET_FILE:orderbook_bench>"
    FAKE_LIB_PATH="$<TARGET_FILE:bench_fake_lib>"
)

add_dependencies(bench_driver_tests orderbook_bench bench_fake_lib)

include(GoogleTest)
gtest_discover_tests(bench_driver_tests TEST_PREFIX driver.)
