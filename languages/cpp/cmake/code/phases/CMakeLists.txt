cmake_minimum_required(VERSION 3.16)
project(demo CXX)

message(STATUS "configure: reading CMakeLists.txt")

add_library(util STATIC util.cpp)
target_include_directories(util PUBLIC include)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE util)

install(TARGETS app DESTINATION bin)
