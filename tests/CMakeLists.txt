add_executable(orderbook_tests
    bitmap_test.cpp
    side_index_test.cpp
    window_test.cpp
    price_levels_test.cpp
    order_queue_test.cpp
    order_table_test.cpp
    id_map_test.cpp
    pool_test.cpp
    node_pool_test.cpp
    book_config_test.cpp
    add_order_test.cpp
    cancel_order_test.cpp
    modify_order_test.cpp
    matching_test.cpp
    fill_or_kill_test.cpp
    market_order_test.cpp
    self_trade_test.cpp
    order_result_test.cpp
    feed_test.cpp
    depth_test.cpp
    price_band_test.cpp
    price_window_test.cpp
    trade_print_test.cpp
    moved_book_test.cpp
    random_test.cpp
    allocation_test.cpp
)

target_link_libraries(orderbook_tests
    PRIVATE
    orderbook_lib
    GTest::gtest_main
)

target_include_directories(orderbook_tests
    PRIVATE
)

include(GoogleTest)
gtest_discover_tests(orderbook_tests)

# The same sources with the benchmark counters on, as the label build uses them
add_executable(orderbook_counters_tests
    ${CMAKE_SOURCE_DIR}/src/lib/trade.cpp
    ${CMAKE_SOURCE_DIR}/src/lib/orderbook.cpp
    bench_counters_test.cpp
)

target_compile_definitions(orderbook_counters_tests PRIVATE ORDERBOOK_BENCH_COUNTERS)

target_include_directories(orderbook_counters_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/lib)

target_link_libraries(orderbook_counters_tests
    PRIVATE
    GTest::gtest_main
)

gtest_discover_tests(orderbook_counters_tests)

# The random runs with a small order table, so that its pages move and its overflow is used
add_executable(orderbook_small_table_tests
    ${CMAKE_SOURCE_DIR}/src/lib/trade.cpp
    ${CMAKE_SOURCE_DIR}/src/lib/orderbook.cpp
    random_test.cpp
)

target_compile_definitions(orderbook_small_table_tests PRIVATE
    ORDERBOOK_TABLE_PAGE_SIZE=64
    ORDERBOOK_TABLE_THRESHOLD=8
    ORDERBOOK_BENCH_COUNTERS
)

target_include_directories(orderbook_small_table_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/lib)

target_link_libraries(orderbook_small_table_tests
    PRIVATE
    GTest::gtest_main
)

gtest_discover_tests(orderbook_small_table_tests)
