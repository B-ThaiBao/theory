cmake_minimum_required(VERSION 3.16)
project(rpath CXX)

set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-rpath -Wl,$ORIGIN")

add_executable(app main.cpp)
target_link_libraries(app ${CMAKE_SOURCE_DIR}/vendor/libext.so)

install(TARGETS app DESTINATION by_targets)
install(PROGRAMS ${CMAKE_BINARY_DIR}/app DESTINATION by_programs)
