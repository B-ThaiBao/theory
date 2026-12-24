cmake_minimum_required(VERSION 3.16)
project(cache NONE)

option(QA_BUILD "QA build" OFF)
message(STATUS "QA_BUILD = ${QA_BUILD}")

option(RUN_TESTS "Add the test targets" OFF)
message(STATUS "RUN_TESTS = ${RUN_TESTS}")
unset(RUN_TESTS CACHE)
