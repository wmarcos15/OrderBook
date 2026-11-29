# replay.cpp and scenarios.cpp join the glob when they exist; a library without them
# has no bench_run_replay or bench_run_scenario
file(GLOB BENCH_LIB_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
file(GLOB ENGINE_SOURCES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/lib/*.cpp)

set(BENCH_LIB_INCLUDES
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../harness
    ${PROJECT_SOURCE_DIR}/src/lib
)

# The library the driver loads for the working tree. The tag libraries come from build_libs.sh.
function(add_bench_lib target name flags)
    add_library(${target} SHARED ${BENCH_LIB_SOURCES} ${ENGINE_SOURCES})

    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME bench-${name}
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        POSITION_INDEPENDENT_CODE ON
    )

    target_include_directories(${target} PRIVATE ${BENCH_LIB_INCLUDES})

    target_compile_definitions(${target}
        PRIVATE
        BENCH_API=3
        BENCH_LIB_NAME="${name}"
        BENCH_LIB_COMMIT="working-tree"
        BENCH_LIB_FLAGS="${flags}"
        ${ARGN}
    )

    target_compile_options(${target} PRIVATE -Wall -Wextra)
endfunction()

add_bench_lib(bench_lib_main main "")
add_bench_lib(bench_lib_main_labels main-labels "labels"
    ORDERBOOK_BENCH_COUNTERS
    BENCH_LABELS
)
