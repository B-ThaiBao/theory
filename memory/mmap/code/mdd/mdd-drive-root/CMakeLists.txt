cmake_minimum_required (VERSION 3.10)
project (MDD C CXX)

# Sets core.hooksPath for the umbrella and all initialized submodules during configure.
# Handles the common `git clone --recursive` + cmake workflow automatically.
# Note: does NOT pre-warm pre-commit environments or wire mdd-drive-ui (npm/husky).
# For full setup including pre-commit pre-warming run: sh scripts/setup-hooks.sh
find_program(GIT_EXECUTABLE git)
if(GIT_EXECUTABLE)
  foreach(_repo_dir
      "${CMAKE_SOURCE_DIR}"
      "${CMAKE_SOURCE_DIR}/mdd-drive-backend"
      "${CMAKE_SOURCE_DIR}/mdd-drive-lcd"
      "${CMAKE_SOURCE_DIR}/xplat"
      "${CMAKE_SOURCE_DIR}/mdd-hwid"
      "${CMAKE_SOURCE_DIR}/mdd-windows"
  )
    if(EXISTS "${_repo_dir}/.githooks" AND EXISTS "${_repo_dir}/.git")
      execute_process(
        COMMAND ${GIT_EXECUTABLE} config --local core.hooksPath .githooks
        WORKING_DIRECTORY ${_repo_dir}
        RESULT_VARIABLE _hooks_result
        ERROR_QUIET OUTPUT_QUIET
      )
      get_filename_component(_repo_name "${_repo_dir}" NAME)
      if(_hooks_result EQUAL 0)
        message(STATUS "Git hooks: [${_repo_name}] core.hooksPath = .githooks")
      else()
        message(WARNING "Git hooks: [${_repo_name}] could not set core.hooksPath — hooks inactive")
      endif()
    endif()
  endforeach()
endif()

set (CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/CMake)
include(ExternalProject)
include(cotire)

# The version number
set(MDProxy_VERSION_MAJOR 1)
set(MDProxy_VERSION_MINOR 0)

set(XPLAT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/xplat)
set(3RDPARTY_DIR ${XPLAT_DIR}/3rdparty)

# Compiler settings
if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif(CMAKE_BUILD_TYPE STREQUAL "Debug")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QA_BUILD "QA build: enable QA device detection (e.g. OCM headers)" OFF)
# FD-6708 | OPTEL telemetry. OFF by default. When ON, requires opentelemetry-cpp
# (provided via the vcpkg toolchain) and the nested optel-collector-cpp submodule
# under mdd-drive-optel-cpp ('git submodule update --init --recursive').
# scripts/Helper/build_linux.sh --optel wires the toolchain + this option for CI.
option(MDD_ENABLE_OPTEL "Enable OPTEL (OpenTelemetry) metrics export from mdd" OFF)
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -std=c++17 -w -g -DMDD_DEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -std=c++17 -w -g -O3") #Always include symbols in Release, they will be stripped into separate file by root
if(QA_BUILD)
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -DQA_BUILD")
endif()

set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-rpath -Wl,$ORIGIN")

configure_file(${XPLAT_DIR}/set_compiler.sh.in ${CMAKE_CURRENT_BINARY_DIR}/set_compiler.sh)
set(COMPILER_SCRIPT_PATH /bin/sh ${CMAKE_CURRENT_BINARY_DIR}/set_compiler.sh)

# Debug/Release version
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif(NOT CMAKE_BUILD_TYPE)

if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(CMAKE_BINARY_DIR ${CMAKE_BINARY_DIR}/Debug)
    set(DEBUG_LIB /lib/${CMAKE_LIBRARY_ARCHITECTURE}/libstdc++.so.6)
else()
    set(CMAKE_BINARY_DIR ${CMAKE_BINARY_DIR}/Release)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# openssl
find_package(OpenSSL REQUIRED)
include_directories(${OPENSSL_INCLUDE_DIR})
list(APPEND LIB_LIST ${OPENSSL_LIBRARIES})

# zlib
set(ZLIB_LIBRARY "-lz")
find_package(ZLIB REQUIRED)
include_directories(${ZLIB_INCLUDE_DIR})
list(APPEND MDD_LIB_LIST ${ZLIB_LIBRARIES})

# libcurl
set(CURL_LIBRARY "-lcurl")
find_package(CURL REQUIRED)
include_directories(${CURL_INCLUDE_DIR})
list(APPEND LIB_LIST ${CURL_LIBRARIES})

# sqlite3
find_package (SQLite3 REQUIRED)
include_directories(${SQLite3_INCLUDE_DIRS})
list(APPEND MDD_LIB_LIST ${SQLite3_LIBRARIES})

# uuid
find_package (UUID REQUIRED)
include_directories(${UUID_INCLUDE_DIRS})
list(APPEND MDD_LIB_LIST ${UUID_LIBRARIES})

# std::experimental::filesystem
list(APPEND MDD_LIB_LIST stdc++fs)

# libhpdf/libharu
find_package (libhpdf REQUIRED)
include_directories(${LIBHPDF_INCLUDE_DIRS})
list(APPEND MDD_LIB_LIST ${LIBHPDF_LIBRARIES})

# json11
ExternalProject_Add(json11
                PREFIX json11
                SOURCE_DIR ${3RDPARTY_DIR}/json11
                CMAKE_ARGS
                    -DCMAKE_INSTALL_PREFIX=${CMAKE_CURRENT_BINARY_DIR}/json11
                    -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
)
include_directories(${CMAKE_CURRENT_BINARY_DIR}/json/include/${CMAKE_LIBRARY_ARCHITECTURE})
list(APPEND LIB_LIST ${CMAKE_CURRENT_BINARY_DIR}/json11/lib/${CMAKE_LIBRARY_ARCHITECTURE}/libjson11.a)

include_directories(${XPLAT_DIR}/3rdparty/CxxUrl)
include_directories(${XPLAT_DIR}/3rdparty/SQLiteCpp/include)

#yaml-cpp
ExternalProject_Add(yaml-cpp
                PREFIX yaml-cpp
                SOURCE_DIR ${3RDPARTY_DIR}/yaml-cpp
                CMAKE_ARGS
                    -DCMAKE_INSTALL_PREFIX=${CMAKE_CURRENT_BINARY_DIR}/yaml-cpp
                    -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                    -DYAML_CPP_BUILD_CONTRIB:BOOL=OFF
                    -DYAML_CPP_BUILD_TESTS:BOOL=OFF
                    -DYAML_CPP_BUILD_TOOLS:BOOL=OFF
)
include_directories(${CMAKE_CURRENT_BINARY_DIR}/yaml-cpp/include)
list(APPEND LIB_LIST ${CMAKE_CURRENT_BINARY_DIR}/yaml-cpp/lib/libyaml-cpp.a)

# mdd-hwid
ExternalProject_Add(mdd-hwid
                SOURCE_DIR ${CMAKE_SOURCE_DIR}/mdd-hwid
                CMAKE_ARGS
                    -DCMAKE_INSTALL_PREFIX=${CMAKE_BINARY_DIR}
					-DCMAKE_CXX_FLAGS_NO_WARNINGS:STRING="-w"
					-DCMAKE_BUILD_TYPE=NO_WARNINGS
                INSTALL_COMMAND ""
)
#Error copying file "/home/opswat/mdd-drive-root/z/Release/src/mdd-hwid-build/src/mdklicense" to "/home/opswat/mdd-drive-root/z/Release/mdklicense".

#opswat@opswat-vm:~/mdd-drive-root/z$ find -name mdklicense
#./mdd-hwid/src/mdd-hwid-build/src/mdklicense

add_custom_command(
        TARGET mdd-hwid POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
                ${CMAKE_BINARY_DIR}/../mdd-hwid-prefix/src/mdd-hwid-build/src/mdklicense
                ${CMAKE_BINARY_DIR}/mdklicense
)


# MDProxy
include_directories(${XPLAT_DIR}/mdproxy)
add_executable(MDProxy
    ${XPLAT_DIR}/client/mdproxy.cpp
    ${XPLAT_DIR}/client/Conf.cpp
    ${XPLAT_DIR}/client/CleanFileRecord.cpp

    ${XPLAT_DIR}/client/infection/FileScanJob.cpp
    ${XPLAT_DIR}/client/infection/FileScanTask.cpp
    ${XPLAT_DIR}/client/infection/FileScanWorker.cpp
    ${XPLAT_DIR}/client/infection/InRunResultCache.cpp
    ${XPLAT_DIR}/client/infection/FileSystemWorker.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Backup.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Column.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Database.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Exception.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Statement.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Transaction.cpp
    ${XPLAT_DIR}/client/infection/database.cpp
    ${XPLAT_DIR}/client/infection/SkipByHashLookup.cpp

    ${XPLAT_DIR}/client/infection/ProcessScanJob.cpp
    ${XPLAT_DIR}/client/infection/ProcessScanTask.cpp
    ${XPLAT_DIR}/client/infection/ProcessScanWorker.cpp

    ${XPLAT_DIR}/client/infection/Job.cpp
    ${XPLAT_DIR}/client/infection/JobController.cpp
    ${XPLAT_DIR}/client/infection/Task.cpp
    ${XPLAT_DIR}/client/infection/TaskProcessor.cpp
    ${XPLAT_DIR}/client/infection/Worker.cpp
    ${XPLAT_DIR}/utils/EzCurl.cpp
    ${XPLAT_DIR}/utils/os_spec/Filesystem_unix.cpp
    ${XPLAT_DIR}/utils/os_spec/OsUtils_unix.cpp
    ${XPLAT_DIR}/client/Mdproxy_linux.cpp
    ${XPLAT_DIR}/utils/os_spec/ProcUtils_linux.cpp
    ${XPLAT_DIR}/utils/HashAlg/MD5.c
)
target_include_directories(MDProxy PRIVATE ${XPLAT_DIR}/3rdparty/SQLiteCpp/include)

set_target_properties(MDProxy PROPERTIES OUTPUT_NAME "mdproxy")


target_link_libraries(MDProxy
                ${OPENSSL_LIBRARIES}
                ${CMAKE_DL_LIBS}
		${LIB_LIST}
		${XPLAT_DIR}/oesis/linux/bin/detection/x64/release/libwaapi.so
        ${DEBUG_LIB}
        sqlite3
        ${ZLIB_LIBRARIES}
)

add_dependencies(MDProxy json11 yaml-cpp)

#wsclient
#include_directories(${XPLAT_DIR}/3rdparty/Simple-WebSocket-Server)
#include_directories(${XPLAT_DIR}/3rdparty/json11)
include(mdd-drive-lcd/CMakeLists.txt)
add_executable(wsclient
    ${MDD_WSCLIENT_SOURCES}
)

target_link_libraries(wsclient
                ${OPENSSL_LIBRARIES}
                ${CMAKE_DL_LIBS}
		${LIB_LIST}
		${MDD_LIB_LIST}
        ${DEBUG_LIB}
)

add_dependencies(wsclient mdd-hwid MDProxy yaml-cpp)
#end wsclient

#mdd-engine-launch
add_executable(mdd-engine-launch tools/mdd-engine-launch.c)
#end mdd-engine-launch

#mdd
include(mdd-drive-backend/CMakeLists.txt)
add_executable(mdd
    ${MDD_BACKEND_SOURCES}
    ${XPLAT_DIR}/utils/EzCurl.cpp
    ${XPLAT_DIR}/utils/os_spec/OsUtils_unix.cpp
    ${XPLAT_DIR}/utils/os_spec/Filesystem_unix.cpp
    ${XPLAT_DIR}/client/Mdproxy_proxy.cpp
    ${XPLAT_DIR}/client/CleanFileRecord.cpp
    ${XPLAT_DIR}/3rdparty/json11/json11.cpp
    ${XPLAT_DIR}/mdd/slots/ConfigSlots.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Backup.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Column.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Database.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Exception.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Statement.cpp
    ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Transaction.cpp
    ${XPLAT_DIR}/utils/HashAlg/MD5.c
    ${XPLAT_DIR}/3rdparty/zlib/contrib/minizip/zip.c
    ${XPLAT_DIR}/3rdparty/zlib/contrib/minizip/unzip.c
    ${XPLAT_DIR}/3rdparty/zlib/contrib/minizip/ioapi.c
    ${XPLAT_DIR}/3rdparty/CxxUrl/url.cpp
)

add_definitions(-D_MDD_)

set_target_properties(mdd PROPERTIES OUTPUT_NAME "mdd")

file(READ "/etc/issue" ETC_ISSUE)
string(REGEX MATCH "Debian|Ubuntu" DIST ${ETC_ISSUE})

if(DIST STREQUAL "Debian")
	message(STATUS "Found Debian distro")
	target_compile_definitions(mdd PUBLIC SQLITE_USE_LEGACY_STRUCT)
else()
	message(STATUS "Found no n-Debian distro")
endif()

target_link_libraries(mdd
                ${OPENSSL_LIBRARIES}
                ${CMAKE_DL_LIBS}
		${LIB_LIST}
		${MDD_LIB_LIST}
        ${DEBUG_LIB}
)

if(MDD_ENABLE_OPTEL)
    add_subdirectory(mdd-drive-optel-cpp)
    target_compile_definitions(mdd PRIVATE MDD_ENABLE_OPTEL)
    target_link_libraries(mdd mdd_drive::optel)
endif()

add_dependencies(mdd mdd-hwid MDProxy yaml-cpp)

#end mdd

set(BACKEND_DIR ${CMAKE_SOURCE_DIR}/mdd-drive-backend)

#unittest
#mdd-power-key (FD-8510): holds logind's power-key inhibitor and turns the hardware power button
# into one message to the backend. Its own executable and systemd unit, so that the protection does
# not depend on the backend or the UI being up. libsystemd is loaded at run time (SystemdApi): the
# build image has its runtime but not its development files, so nothing here links or includes it.
# Everything but LogindBus and main is in MDD_POWER_KEY_CORE_SOURCES, which the unit tests link.
set(MDD_POWER_KEY_CORE_SOURCES
    ${BACKEND_DIR}/PowerKey/InputDeviceSet.cpp
    ${BACKEND_DIR}/PowerKey/EvdevOpener.cpp
    ${BACKEND_DIR}/PowerKey/InputNodeWatcher.cpp
    ${BACKEND_DIR}/PowerKey/PowerButtonRelay.cpp
    ${BACKEND_DIR}/PowerKey/PowerKeyService.cpp
    ${BACKEND_DIR}/PowerKey/ProtectionSupervisor.cpp
    ${BACKEND_DIR}/PowerKey/SdNotify.cpp
    ${BACKEND_DIR}/PowerKey/SystemdApi.cpp
    ${BACKEND_DIR}/PowerKey/WsPowerButtonNotifier.cpp
)
add_executable(mdd-power-key
    ${BACKEND_DIR}/PowerKey/mdd-power-key.cpp
    ${BACKEND_DIR}/PowerKey/LogindBus.cpp
    ${MDD_POWER_KEY_CORE_SOURCES}
)
target_link_libraries(mdd-power-key ${CMAKE_DL_LIBS} ${OPENSSL_LIBRARIES} ${CMAKE_THREAD_LIBS_INIT} -static-libgcc -static-libstdc++)
#end mdd-power-key

option(MDD_TEST "Unit Test off by default" OFF) #OFF by default
if (MDD_TEST)
    message("Adding tests for mdd")

    set(BACKEND_TEST_DIR ${BACKEND_DIR}/test)
    # want to add unittest for mdd-drive-backend/main.cpp, but there is main() inside already
    # to avoid multidefinition of main(), make a copy of mdd-drive-backend/main.cpp in test with name backend_main.cpp, and
    # change main() to another name
    # just backup the empty backend_main.cpp before copying from mdd-drive-backend/main.cpp
    set(BACKEND_MAIN_BACKUP ${BACKEND_DIR}/test/backend_main_backup.cpp)
    set(BACKEND_MAIN ${BACKEND_DIR}/test/backend_main.cpp)

    execute_process( COMMAND rm -f ${BACKEND_MAIN_BACKUP} )
    execute_process( COMMAND cp -f ${BACKEND_MAIN} ${BACKEND_MAIN_BACKUP} )
    execute_process( COMMAND cp -f ${BACKEND_DIR}/main.cpp ${BACKEND_MAIN} )
    execute_process( COMMAND sed -i -e "s/int main(/int main_renamed_to_avoid_multiple(/g" ${BACKEND_MAIN} )

    include_directories(${BACKEND_DIR})
    include_directories(${XPLAT_DIR}/3rdparty/yaml-cpp/include)

    # Locate GTest
    find_package(GTest REQUIRED)
    include_directories(${GTEST_INCLUDE_DIRS})
    list(APPEND MDD_LIB_LIST ${GTEST_LIBRARIES})

    # All backend sources except main.cpp: backend_main.cpp (a renamed copy of
    # main.cpp) supplies the entry point for the test binary, so including
    # main.cpp too would duplicate it. Without this, RunMdd/RunCmdLineTools and
    # the rest of the backend are absent and the link fails.
    set(MDD_SOURCES_NO_MAIN ${MDD_BACKEND_SOURCES})
    list(REMOVE_ITEM MDD_SOURCES_NO_MAIN ${BACKEND_DIR}/main.cpp)

    # mdd_test compiles json11.cpp directly (same as mdd); do not also link libjson11.a.
    set(MDD_TEST_LIB_LIST ${LIB_LIST})
    list(REMOVE_ITEM MDD_TEST_LIB_LIST ${CMAKE_CURRENT_BINARY_DIR}/json11/lib/${CMAKE_LIBRARY_ARCHITECTURE}/libjson11.a)

    add_executable(mdd_test
        ${BACKEND_TEST_DIR}/backend_main.cpp # empty first.
                                # then fullfiled by mdd-drive-backend/main.cpp with
                                # entry point main() is renamed to avoid multi definition
        ${MDD_SOURCES_NO_MAIN}
        ${XPLAT_DIR}/utils/EzCurl.cpp
        ${XPLAT_DIR}/utils/os_spec/OsUtils_unix.cpp
        ${XPLAT_DIR}/utils/os_spec/Filesystem_unix.cpp
        ${XPLAT_DIR}/client/Mdproxy_proxy.cpp
        ${XPLAT_DIR}/client/CleanFileRecord.cpp
        ${XPLAT_DIR}/client/infection/InRunResultCache.cpp # FD-8503
        ${XPLAT_DIR}/3rdparty/json11/json11.cpp
        ${XPLAT_DIR}/mdd/slots/ConfigSlots.cpp
        ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Backup.cpp
        ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Column.cpp
        ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Database.cpp
        ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Exception.cpp
        ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Statement.cpp
        ${XPLAT_DIR}/3rdparty/SQLiteCpp/src/Transaction.cpp
        ${XPLAT_DIR}/utils/HashAlg/MD5.c
        ${XPLAT_DIR}/3rdparty/zlib/contrib/minizip/zip.c
        ${XPLAT_DIR}/3rdparty/zlib/contrib/minizip/unzip.c
        ${XPLAT_DIR}/3rdparty/zlib/contrib/minizip/ioapi.c
        ${XPLAT_DIR}/3rdparty/CxxUrl/url.cpp

        ${BACKEND_TEST_DIR}/test_database.cpp
        ${BACKEND_TEST_DIR}/test_IgnitionConfig.cpp
        ${BACKEND_TEST_DIR}/test_media.cpp
        ${BACKEND_TEST_DIR}/test_ClearTextSource.cpp # FD-8543 / FD-8629
        ${BACKEND_TEST_DIR}/test_NetworkManager.cpp
        ${BACKEND_TEST_DIR}/test_scan.cpp
        ${BACKEND_TEST_DIR}/test_ReportFiles.cpp # FD-8555 / FD-8570
        ${BACKEND_TEST_DIR}/test_Engine.cpp
        ${BACKEND_TEST_DIR}/test_JsonWrite.cpp
        ${BACKEND_TEST_DIR}/test_MsgServer.cpp
        ${BACKEND_TEST_DIR}/test_PdfReport.cpp
        ${BACKEND_TEST_DIR}/test_TxtReport.cpp
        ${BACKEND_TEST_DIR}/test_backend_main.cpp
        ${BACKEND_TEST_DIR}/test_Utils.cpp
        ${BACKEND_TEST_DIR}/test_DeviceLayout.cpp # FD-8549: the unit suite never touches the machine it runs on
        ${BACKEND_TEST_DIR}/test_HardwareScanRecommendation.cpp
        ${BACKEND_TEST_DIR}/test_ScanWorkerThreadCount.cpp
        ${BACKEND_TEST_DIR}/test_DiskSpaceShortage.cpp # FD-8653
        ${BACKEND_TEST_DIR}/test_ScanWorkerCount.cpp
        ${BACKEND_TEST_DIR}/test_InRunResultCache.cpp # FD-8503
        ${BACKEND_TEST_DIR}/test_InRunResultCacheToggle.cpp
        ${BACKEND_TEST_DIR}/test_InRunResultCacheBudget.cpp
        # ${BACKEND_TEST_DIR}/test_ScanAdmission.cpp  # removed in FD-7094, local test-build workaround
        ${BACKEND_TEST_DIR}/test_SmartScanProfile.cpp
        ${BACKEND_TEST_DIR}/test_CurlRetry.cpp
        ${BACKEND_TEST_DIR}/test_string_cast.cpp
        ${BACKEND_TEST_DIR}/test_HashListDatabase.cpp
        ${BACKEND_TEST_DIR}/test_InPlaceQuarantine.cpp
        ${BACKEND_TEST_DIR}/test_ForensicPackage.cpp
        ${BACKEND_TEST_DIR}/test_ForensicScan.cpp
        ${BACKEND_TEST_DIR}/test_ForensicSigning.cpp
        ${BACKEND_TEST_DIR}/test_SecretText.cpp # FD-8748
        ${BACKEND_TEST_DIR}/test_ForensicEngines.cpp
        ${BACKEND_TEST_DIR}/test_QuarantineVerdict.cpp
        ${BACKEND_TEST_DIR}/test_ActionLog.cpp
        ${BACKEND_TEST_DIR}/test_MdCoreSkipByHashAdapter.cpp
        ${BACKEND_TEST_DIR}/test_UpdateWorkflow.cpp
        ${BACKEND_TEST_DIR}/test_EngineReadiness.cpp
        ${BACKEND_TEST_DIR}/test_BootstrapLifecycle.cpp
        ${BACKEND_TEST_DIR}/test_UpdateOrchestration.cpp
        ${BACKEND_TEST_DIR}/test_UpdateArchitecture.cpp
        ${BACKEND_TEST_DIR}/test_OnlineUpdateAvailability.cpp
        ${BACKEND_TEST_DIR}/test_InFlightAdmissionScheduler.cpp
        ${BACKEND_TEST_DIR}/test_UpdatePublicationTiming.cpp
        ${BACKEND_TEST_DIR}/test_UpdateLiveSequentialPublication.cpp
        ${BACKEND_TEST_DIR}/test_UpdateCompletion.cpp
        ${BACKEND_TEST_DIR}/test_UpdateDeploymentPolicy.cpp
        ${BACKEND_TEST_DIR}/test_UpdateCoreEngineState.cpp
        ${BACKEND_TEST_DIR}/test_UpdateDescriptorParser.cpp
        ${BACKEND_TEST_DIR}/test_UpdateCoreAdapters.cpp
        ${BACKEND_TEST_DIR}/test_UpdateConfigurationLease.cpp
        ${BACKEND_TEST_DIR}/test_ScanActivationLease.cpp
        ${BACKEND_TEST_DIR}/test_ScanActivationIntegration.cpp
        ${BACKEND_TEST_DIR}/test_ScanEngineGuard.cpp
        ${BACKEND_TEST_DIR}/test_SubmissionGate.cpp
        ${BACKEND_TEST_DIR}/test_ScanEngineSelectionReadiness.cpp
        ${BACKEND_TEST_DIR}/test_CustomScanTechnologySelection.cpp
        ${BACKEND_TEST_DIR}/test_EngineDownloadProgress.cpp
        ${BACKEND_TEST_DIR}/test_EntitledEngineInventory.cpp
        ${BACKEND_TEST_DIR}/test_EngineUpdateSession.cpp
        ${BACKEND_TEST_DIR}/test_CoreTransferTelemetry.cpp
        ${BACKEND_TEST_DIR}/test_OcmArchitecture.cpp
        ${BACKEND_TEST_DIR}/test_Telemetry.cpp
        ${BACKEND_TEST_DIR}/test_OcmEnrollmentLifecycle.cpp
        ${BACKEND_TEST_DIR}/test_UpgradePackageStore.cpp
        ${BACKEND_TEST_DIR}/test_UpgradePackageIntegration.cpp
        ${BACKEND_TEST_DIR}/test_PowerKey.cpp
        ${MDD_POWER_KEY_CORE_SOURCES}
        ${BACKEND_TEST_DIR}/main.cpp
    )

    target_compile_definitions(mdd_test PRIVATE MDD_SOURCE_ROOT="${CMAKE_SOURCE_DIR}" MDD_BUILD_TEST=1)

    add_dependencies(mdd_test yaml-cpp)

    target_link_libraries(mdd_test
                    ${OPENSSL_LIBRARIES}
                    ${CMAKE_DL_LIBS}
                    ${MDD_TEST_LIB_LIST}
                    ${MDD_LIB_LIST}
                    ${CMAKE_THREAD_LIBS_INIT}
                    -static-libgcc -static-libstdc++
                    pthread
            )

    # FD-8510: the power key service's tests alone, without building the whole backend.
    add_executable(mdd_power_key_test
        ${BACKEND_TEST_DIR}/test_PowerKey.cpp
        ${MDD_POWER_KEY_CORE_SOURCES}
    )
    target_link_libraries(mdd_power_key_test ${GTEST_BOTH_LIBRARIES} ${CMAKE_DL_LIBS} ${OPENSSL_LIBRARIES} ${CMAKE_THREAD_LIBS_INIT} pthread -static-libgcc -static-libstdc++)

    #execute unittest
    add_custom_target(mdd_ut
        COMMAND ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mdd_test
        COMMENT "execute unittest"
        VERBATIM
        )

    add_custom_target(remove_backup
        COMMAND mv ${BACKEND_MAIN_BACKUP} ${BACKEND_MAIN}
        COMMENT "restore backend_main.cpp and remove the backup"
        VERBATIM
        )
endif()
unset(MDD_TEST CACHE) #Remove from cache to cleanup after making decision
#end mdd unittest

#cppcheck
option(CPPCHECK_EXE "cppcheck off by default" OFF) #OFF by default
find_program(CPPCHECK_EXE NAMES cppcheck)
if (CPPCHECK_EXE)
    add_custom_target(mdd_cppcheck
    COMMAND cppcheck -j 8 --enable=all --quiet ${CMAKE_SOURCE_DIR}/mdd-drive-backend -i${CMAKE_SOURCE_DIR}/mdd-drive-backend/test
        -i${CMAKE_SOURCE_DIR}/mdd-drive-backend/CentralManagementFiles
    COMMENT "execute cppcheck"
    )
endif (CPPCHECK_EXE)
unset(CPPCHECK_EXE CACHE) #Remove from cache to cleanup after making decision


#valgrind
option(VALGRIND_EXE "Valgrind off by default" OFF) #OFF by default
find_program(VALGRIND_EXE NAMES valgrind)
if (VALGRIND_EXE)
    add_custom_target(mdd_valgrind
    COMMAND echo "valgrind --show-leak-kinds=definite --leak-check=full ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mdd"
    #COMMAND valgrind --show-leak-kinds=definite --leak-check=full ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mdd
    #DEPENDS mdd
    COMMENT "execute valgrind"
)
endif (VALGRIND_EXE)
unset(VALGRIND_EXE CACHE) #Remove from cache to cleanup after making decision

find_package(Threads)
target_link_libraries(MDProxy ${CMAKE_THREAD_LIBS_INIT})
target_link_libraries(mdd ${CMAKE_THREAD_LIBS_INIT})

target_link_libraries(mdd -static-libgcc -static-libstdc++)
target_link_libraries(MDProxy -static-libgcc -static-libstdc++)
#wsclient
target_link_libraries(wsclient ${CMAKE_THREAD_LIBS_INIT})
target_link_libraries(wsclient -static-libgcc -static-libstdc++)

# cotire for precompiled header
set(PRECOMPILED_HEADER_DIR ${XPLAT_DIR}/mdproxy)
set_target_properties(MDProxy PROPERTIES COTIRE_ADD_UNITY_BUILD FALSE)
set_target_properties(MDProxy PROPERTIES COTIRE_ENABLE_PRECOMPILED_HEADER TRUE)
set_target_properties(MDProxy PROPERTIES COTIRE_CXX_PREFIX_HEADER_INIT "${PRECOMPILED_HEADER_DIR}/precomp.h")
set_property(DIRECTORY PROPERTY COTIRE_PREFIX_HEADER_IGNORE_PATH ${PRECOMPILED_HEADER_DIR} ${JSON11_INCLUDE_DIR})

cotire(MDProxy)

set(MDDUI_DIR ${CMAKE_SOURCE_DIR}/mdd-drive-ui)
set(MDDUI_LOCALIZATION ${MDDUI_DIR}/mdd-translate-generator)
set(NPM_BUIL_DIR ${CMAKE_BINARY_DIR}/npm-build)

add_custom_target(localization
    COMMAND cd ${MDDUI_LOCALIZATION} && npm install && ./generate_all.sh
    VERBATIM
)

add_custom_target(npm
    COMMAND cd ${MDDUI_DIR} && npm install && npm run build-electron-x64
    VERBATIM
)

# build vpack
add_custom_target(vpack
    COMMAND cd ${CMAKE_SOURCE_DIR}/mdd-drive-backend/CentralManagementFiles/vpack && npm install && npm run build-electron-x64 && node create-manifest.js
    VERBATIM
)

# copy vpack
add_custom_command(TARGET vpack POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/mdd-drive-backend/CentralManagementFiles/vpack/build
    ${CMAKE_BINARY_DIR}/vpack/build
)
# install vpack contents to /vpack directory
install(DIRECTORY ${CMAKE_BINARY_DIR}/vpack/build DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}/opt/ometadefender-drive/vpack USE_SOURCE_PERMISSIONS)

#package generation
set(PACKAGE_DESTINATION_DIR_NAME ometadefender-drive)

execute_process(COMMAND uname -m OUTPUT_VARIABLE ARCH)
set(OESIS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/xplat/oesis/linux)
if (${ARCH} MATCHES x86_64)
set(ARCH_DIR x64)
elseif (${ARCH} MATCHES i*86)
set(ARCH_DIR x86)
endif()

set(OESIS_LIB_DIR ${OESIS_DIR}/bin)
set(OESIS_WAAPI_PATH ${OESIS_LIB_DIR}/detection/${ARCH_DIR}/release/)
set(OESIS_WADEVICEINFO_PATH ${OESIS_LIB_DIR}/deviceinfo/${ARCH_DIR}/release/)
set(OESIS_WALOCAL_PATH ${OESIS_LIB_DIR}/manageability/${ARCH_DIR}/release/)
set(OESIS_WACOLLECTOR_PATH ${OESIS_LIB_DIR}/diagnostics/${ARCH_DIR}/release/)
set(OESIS_WARESOURCE_PATH ${OESIS_LIB_DIR}/${ARCH_DIR}/libwaresource.so)

set(EXTERNAL_LIBS ${OESIS_WAAPI_PATH} ${OESIS_WADEVICEINFO_PATH} ${OESIS_WALOCAL_PATH} ${OESIS_WACOLLECTOR_PATH})

install(PROGRAMS ${CMAKE_BINARY_DIR}/mdproxy DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(PROGRAMS ${CMAKE_BINARY_DIR}/mdd DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(PROGRAMS ${CMAKE_BINARY_DIR}/mdklicense DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(PROGRAMS ${CMAKE_BINARY_DIR}/wsclient DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(PROGRAMS ${CMAKE_BINARY_DIR}/mdd-power-key DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}) # FD-8510
install(FILES ${BACKEND_DIR}/PowerKey/package/mdd-power-key.service DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(FILES ${BACKEND_DIR}/docs/power-button.md DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}/docs)
install(PROGRAMS ${CMAKE_BINARY_DIR}/mdd-engine-launch DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
# FD-8356: the Rust half of the backend (mdd-rs) and its launcher (mdd-run)
if(EXISTS ${CMAKE_SOURCE_DIR}/mdd-drive-backend/rust/mdd-rs.cmake)
    include(mdd-drive-backend/rust/mdd-rs.cmake)
endif()
install(DIRECTORY ${EXTERNAL_LIBS} DESTINATION ${PACKAGE_DESTINATION_DIR_NAME} FILES_MATCHING PATTERN "*.so*")
# FD-8163: since 4.4.11 setup-build-env.sh makes fs/data/updates a symlink to fs/packages/<product>.
# install(DIRECTORY) installs a symlinked source as a symlink, not as its contents, so the package
# carried a dangling `dependencies` link and none of the OS debs (no zfsutils-linux, hence no `zpool`).
# Resolve the link; the trailing slash keeps the debs directly under dependencies/.
get_filename_component(DRIVER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/fs/data/updates REALPATH)
set(DRIVER_DIR ${DRIVER_DIR}/)
file(GLOB DRIVER_DEBS ${DRIVER_DIR}*.deb)
list(FILTER DRIVER_DEBS EXCLUDE REGEX "ometadefender-drive-.*-Linux\\.deb$")
if(NOT DRIVER_DEBS)
    message(WARNING "no OS dependency .deb in ${DRIVER_DIR}: the package would ship an empty dependencies/")
endif()
set(ENGINE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/fs/data/updates/filetype_7z)
set(FONT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/mdd-drive-backend/fonts)
set(LCD_RESOURES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/mdd-drive-lcd/resources)
install(DIRECTORY ${DRIVER_DIR} DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}/dependencies FILES_MATCHING PATTERN "*.deb" PATTERN "ometadefender-drive-*-Linux.deb" EXCLUDE)
install(DIRECTORY ${ENGINE_DIR} DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(DIRECTORY ${FONT_DIR} DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(DIRECTORY ${LCD_RESOURES_DIR} DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(FILES ${OESIS_WARESOURCE_PATH} DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
install(DIRECTORY DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}/Log
    DIRECTORY_PERMISSIONS
    OWNER_WRITE OWNER_READ OWNER_EXECUTE
    GROUP_WRITE GROUP_READ GROUP_EXECUTE
    WORLD_WRITE WORLD_READ WORLD_EXECUTE)

install(DIRECTORY ${MDDUI_DIR}/ui-linux-x64/linux-unpacked/ DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}/ui/ USE_SOURCE_PERMISSIONS)

# FD-7943 | Everything a QA image does differently comes from QA_BUILD, here and in mdd (#ifdef QA_BUILD).
# The Openbox configuration of the kiosk session is installed by mdd-startup; a QA build adds its key
# bindings to the same kiosk configuration. qa-init.sh is run by a QA-built mdd after mdd-init.sh.
set(OPENBOX_CONFIG_DIR ${CMAKE_CURRENT_SOURCE_DIR}/scripts/openbox)
set(OPENBOX_QA_KEYBINDINGS "")
if(QA_BUILD)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OPENBOX_CONFIG_DIR}/qa-keybindings.xml)
    file(READ ${OPENBOX_CONFIG_DIR}/qa-keybindings.xml OPENBOX_QA_KEYBINDINGS)
    set(OPENBOX_QA_KEYBINDINGS "\n${OPENBOX_QA_KEYBINDINGS}  ")
    install(PROGRAMS ${CMAKE_CURRENT_SOURCE_DIR}/scripts/qa-build/qa-init.sh DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}/qa)
endif()
configure_file(${OPENBOX_CONFIG_DIR}/openbox-kiosk.xml.in ${CMAKE_BINARY_DIR}/openbox/lxde-rc.xml @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/openbox/lxde-rc.xml DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}/openbox)


set(CPACK_PACKAGING_INSTALL_PREFIX /opt)

set(CPACK_PACKAGE_VERSION_MAJOR "3")
set(CPACK_PACKAGE_VERSION_MINOR "0")
set(CPACK_PACKAGE_VERSION_PATCH "0")
set(CPACK_PACKAGE_DESCRIPTION "Metadefender Drive")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Metadefender Drive")
set(CPACK_PACKAGE_VENDOR "OPSWAT")
set(CPACK_PACKAGE_CONTACT "")
set(CPACK_PACKAGE_NAME "ometadefender-drive")

set(CPACK_GENERATOR "RPM;DEB")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "OPSWAT")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
# FD-8510: enables and starts the mdd-power-key service with the package that ships it.
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    ${BACKEND_DIR}/PowerKey/package/postinst
    ${BACKEND_DIR}/PowerKey/package/prerm)
set(CPACK_RPM_PACKAGE_AUTOREQPROV "NO")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST /opt)
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_CURRENT_BINARY_DIR};Metadefender;ALL;/")
# FD-8173: refuse to write the package while anything staged for it is still a Git LFS pointer
# (4.4.11 shipped the File Type and Archive engines as pointers and no engine could install).
# CPack ignores CPACK_PRE_BUILD_SCRIPTS before 3.19, which would drop the check silently.
if(CMAKE_VERSION VERSION_LESS 3.19)
    message(FATAL_ERROR "CMake ${CMAKE_VERSION}: packaging needs 3.19+ to check for Git LFS pointers")
endif()
set(CPACK_MDD_CHECK_LFS_MATERIALIZED ${CMAKE_CURRENT_SOURCE_DIR}/scripts/Helper/check_lfs_materialized.sh)
set(CPACK_PRE_BUILD_SCRIPTS ${CMAKE_CURRENT_SOURCE_DIR}/CMake/RejectLfsPointers.cmake)

include(CPack)

#end of package
