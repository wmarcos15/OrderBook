add_library(bench_harness STATIC
    replay_format.cpp
)

target_include_directories(bench_harness
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(bench_harness PUBLIC cxx_std_20)

target_compile_options(bench_harness PRIVATE -Wall -Wextra)
