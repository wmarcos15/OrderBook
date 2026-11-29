add_library(bench_coinbase_convert STATIC
    json_scan.cpp
    coinbase_convert.cpp
)

target_include_directories(bench_coinbase_convert
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_options(bench_coinbase_convert PRIVATE -Wall -Wextra)

target_link_libraries(bench_coinbase_convert
    PUBLIC
    bench_itch_convert
)

add_executable(orderbook_cb2rpl cb_main.cpp)

target_compile_options(orderbook_cb2rpl PRIVATE -Wall -Wextra)

target_link_libraries(orderbook_cb2rpl PRIVATE bench_coinbase_convert)

add_executable(bench_coinbase_tests
    tests/decimal_test.cpp
    tests/json_scan_test.cpp
    tests/coinbase_convert_test.cpp
)

target_link_libraries(bench_coinbase_tests
    PRIVATE
    bench_coinbase_convert
    GTest::gtest_main
)

include(GoogleTest)
gtest_discover_tests(bench_coinbase_tests TEST_PREFIX coinbase.)
