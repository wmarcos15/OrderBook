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
