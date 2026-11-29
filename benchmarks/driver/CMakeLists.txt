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
