cmake_minimum_required(VERSION 3.19)
project(package CXX)

add_executable(app main.cpp)
install(TARGETS app DESTINATION demo)

# a symlinked source directory, as fs/data/updates -> ../packages/mdd in MDD
install(DIRECTORY ${CMAKE_SOURCE_DIR}/updates DESTINATION demo/link_plain)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/updates/ DESTINATION demo/link_slash)
get_filename_component(real_dir ${CMAKE_SOURCE_DIR}/updates REALPATH)
install(DIRECTORY ${real_dir}/ DESTINATION demo/real_slash)

set(CPACK_PACKAGE_NAME demo)
set(CPACK_PACKAGE_VERSION 1.2.3)
set(CPACK_PACKAGING_INSTALL_PREFIX /opt)
set(CPACK_DEBIAN_PACKAGE_MAINTAINER demo)
include(CPack)
