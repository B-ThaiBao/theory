cmake_minimum_required(VERSION 3.16)
project(custom CXX)

# build-time code generation: reruns only when answer.txt changes
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/answer.h
    COMMAND sh ${CMAKE_SOURCE_DIR}/gen.sh ${CMAKE_SOURCE_DIR}/answer.txt ${CMAKE_BINARY_DIR}/answer.h
    DEPENDS ${CMAKE_SOURCE_DIR}/answer.txt
    COMMENT "generating answer.h")

add_executable(app main.cpp ${CMAKE_BINARY_DIR}/answer.h)
target_include_directories(app PRIVATE ${CMAKE_BINARY_DIR})

add_custom_command(TARGET app POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:app> ${CMAKE_BINARY_DIR}/app_copy
    COMMENT "post-build copy")

add_custom_target(docs COMMAND echo "docs: running")
add_custom_target(stamp ALL COMMAND echo "stamp: running")
