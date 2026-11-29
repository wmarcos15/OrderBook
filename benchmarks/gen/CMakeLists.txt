add_library(bench_gen STATIC
    calibration.cpp
    generator.cpp
    itch_writer.cpp
)

target_include_directories(bench_gen
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(bench_gen
    PUBLIC
    bench_harness
    orderbook_lib
)

target_compile_options(bench_gen PRIVATE -Wall -Wextra)

add_executable(orderbook_gen gen_main.cpp)

target_link_libraries(orderbook_gen PRIVATE bench_gen)

target_compile_options(orderbook_gen PRIVATE -Wall -Wextra)
