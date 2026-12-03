# replay.cpp and scenarios.cpp join the glob when they exist; a library without them
# has no bench_run_replay or bench_run_scenario
file(GLOB BENCH_LIB_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
file(GLOB ENGINE_SOURCES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/lib/*.cpp)
file(GLOB BENCH_LIB_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/*_test.cpp)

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
        BENCH_API=4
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
add_bench_lib(bench_lib_main_feed main-feed "feed"
    BENCH_FEED
)

add_executable(bench_lib_tests
    ${BENCH_LIB_SOURCES}
    ${ENGINE_SOURCES}
    ${BENCH_LIB_TEST_SOURCES}
)

target_include_directories(bench_lib_tests PRIVATE
    ${BENCH_LIB_INCLUDES}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)

target_compile_definitions(bench_lib_tests
    PRIVATE
    BENCH_API=4
    BENCH_LIB_NAME="main"
    BENCH_LIB_COMMIT="working-tree"
    BENCH_LIB_FLAGS=""
)

target_compile_options(bench_lib_tests PRIVATE -Wall -Wextra)

target_link_libraries(bench_lib_tests
    PRIVATE
    GTest::gtest_main
)

include(GoogleTest)
gtest_discover_tests(bench_lib_tests TEST_PREFIX bench_lib.)

# The same tests with the engine counters on, as in the labels library
add_executable(bench_lib_labels_tests
    ${BENCH_LIB_SOURCES}
    ${ENGINE_SOURCES}
    ${BENCH_LIB_TEST_SOURCES}
)

target_include_directories(bench_lib_labels_tests PRIVATE
    ${BENCH_LIB_INCLUDES}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)

target_compile_definitions(bench_lib_labels_tests
    PRIVATE
    BENCH_API=4
    BENCH_LIB_NAME="main-labels"
    BENCH_LIB_COMMIT="working-tree"
    BENCH_LIB_FLAGS=""
    ORDERBOOK_BENCH_COUNTERS
    BENCH_LABELS
)

target_compile_options(bench_lib_labels_tests PRIVATE -Wall -Wextra)

target_link_libraries(bench_lib_labels_tests
    PRIVATE
    GTest::gtest_main
)

gtest_discover_tests(bench_lib_labels_tests TEST_PREFIX bench_lib_labels.)

# The same tests with the feed on, as in the feed library
add_executable(bench_lib_feed_tests
    ${BENCH_LIB_SOURCES}
    ${ENGINE_SOURCES}
    ${BENCH_LIB_TEST_SOURCES}
)

target_include_directories(bench_lib_feed_tests PRIVATE
    ${BENCH_LIB_INCLUDES}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)

target_compile_definitions(bench_lib_feed_tests
    PRIVATE
    BENCH_API=4
    BENCH_LIB_NAME="main-feed"
    BENCH_LIB_COMMIT="working-tree"
    BENCH_LIB_FLAGS=""
    BENCH_FEED
)

target_compile_options(bench_lib_feed_tests PRIVATE -Wall -Wextra)

target_link_libraries(bench_lib_feed_tests
    PRIVATE
    GTest::gtest_main
)

gtest_discover_tests(bench_lib_feed_tests TEST_PREFIX bench_lib_feed.)
