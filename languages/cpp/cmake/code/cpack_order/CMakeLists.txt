cmake_minimum_required(VERSION 3.16)
project(cpack_order NONE)

set(CPACK_PACKAGE_VERSION 1.0.0)
include(CPack)
set(CPACK_PACKAGE_VERSION 9.9.9)
message(STATUS "after include(CPack): ${CPACK_PACKAGE_VERSION}")
