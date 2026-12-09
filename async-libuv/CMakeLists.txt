cmake_minimum_required(VERSION 3.20)

project(async_libuv LANGUAGES CXX)

add_executable(libuv_timer timer.cpp)
add_executable(libuv_file file.cpp)

target_compile_features(libuv_timer PRIVATE cxx_std_23)
target_compile_features(libuv_file PRIVATE cxx_std_23)

target_link_libraries(libuv_timer PRIVATE uv)
target_link_libraries(libuv_file PRIVATE uv)

if(BUILD_TESTING)
    foreach(case IN ITEMS two_files missing_file)
        add_test(NAME libuv_file_${case}
            COMMAND ${CMAKE_COMMAND}
                "-DPROGRAM=$<TARGET_FILE:libuv_file>"
                "-DSAMPLE=${CMAKE_CURRENT_SOURCE_DIR}/sample.txt"
                "-DCASE=${case}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/file_test.cmake")
    endforeach()
endif()