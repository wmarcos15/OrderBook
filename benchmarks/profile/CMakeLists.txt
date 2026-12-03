# The library sources are built straight into the executable, so the profiler sees the engine
# inlined as it is in a tag library. The counting operator new is not needed here.
file(GLOB PROFILE_LIB_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../lib/*.cpp)
file(GLOB PROFILE_ENGINE_SOURCES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/lib/*.cpp)

add_executable(orderbook_profile
    driver.cpp
    ${PROFILE_LIB_SOURCES}
    ${PROFILE_ENGINE_SOURCES}
)

target_include_directories(orderbook_profile PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../lib
    ${CMAKE_CURRENT_SOURCE_DIR}/../driver
    ${CMAKE_CURRENT_SOURCE_DIR}/../harness
    ${PROJECT_SOURCE_DIR}/src/lib
)

target_compile_definitions(orderbook_profile
    PRIVATE
    BENCH_API=4
    BENCH_LIB_NAME="profile"
    BENCH_LIB_COMMIT="working-tree"
    BENCH_LIB_FLAGS=""
)

target_link_libraries(orderbook_profile PRIVATE bench_driver_core)

target_compile_options(orderbook_profile PRIVATE -Wall -Wextra)
