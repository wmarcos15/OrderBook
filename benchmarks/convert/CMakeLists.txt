find_package(ZLIB REQUIRED)

add_library(bench_convert_common STATIC
    gz_reader.cpp
    sha256.cpp
    fifo_book.cpp
    flow_stats.cpp
)

target_include_directories(bench_convert_common
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(bench_convert_common PUBLIC cxx_std_20)

target_compile_options(bench_convert_common PRIVATE -Wall -Wextra)

target_link_libraries(bench_convert_common
    PUBLIC
    ZLIB::ZLIB
    bench_harness
)

# The ITCH converter replays what it writes into the engine, for --verify
add_library(bench_itch_convert STATIC itch_convert.cpp)

target_compile_options(bench_itch_convert PRIVATE -Wall -Wextra)

target_link_libraries(bench_itch_convert
    PUBLIC
    bench_convert_common
    orderbook_lib
)

add_executable(orderbook_itch2rpl itch_main.cpp)

target_compile_options(orderbook_itch2rpl PRIVATE -Wall -Wextra)

target_link_libraries(orderbook_itch2rpl PRIVATE bench_itch_convert)

add_executable(bench_convert_tests
    tests/sha256_test.cpp
    tests/gz_reader_test.cpp
    tests/fifo_book_test.cpp
    tests/flow_stats_test.cpp
    tests/itch_convert_test.cpp
)

target_include_directories(bench_convert_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)

target_link_libraries(bench_convert_tests
    PRIVATE
    bench_itch_convert
    GTest::gtest_main
)

include(GoogleTest)
gtest_discover_tests(bench_convert_tests TEST_PREFIX convert.)
