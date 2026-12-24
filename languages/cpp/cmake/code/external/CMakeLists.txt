cmake_minimum_required(VERSION 3.16)
project(external CXX)
include(ExternalProject)

ExternalProject_Add(mini
    PREFIX mini
    SOURCE_DIR ${CMAKE_SOURCE_DIR}/third_party/mini
    CMAKE_ARGS -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}/mini_install)

add_executable(app main.cpp)
target_include_directories(app PRIVATE ${CMAKE_BINARY_DIR}/mini_install/include)
target_link_libraries(app ${CMAKE_BINARY_DIR}/mini_install/lib/libmini.a)
add_dependencies(app mini)
