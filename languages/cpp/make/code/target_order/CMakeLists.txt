cmake_minimum_required(VERSION 3.16)
project(target_order CXX)

set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_SOURCE_DIR}/slow.sh)

add_executable(first first_main.cpp first_1.cpp first_2.cpp first_3.cpp)
add_executable(second second_main.cpp second_1.cpp second_2.cpp second_3.cpp)

if(ORDER)
    add_dependencies(second first)
endif()
