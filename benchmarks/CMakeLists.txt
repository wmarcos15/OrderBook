# Every part has its own CMakeLists.txt; the ones that exist are built.
foreach(part harness lib driver convert coinbase gen profile)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${part}/CMakeLists.txt)
        add_subdirectory(${part})
    endif()
endforeach()
