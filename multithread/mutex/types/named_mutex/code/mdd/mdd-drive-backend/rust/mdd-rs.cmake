# FD-8356 -- builds the Rust half of the backend (mdd-rs) and packages it next
# to the C++ mdd. Included by the umbrella CMakeLists.txt after
# PACKAGE_DESTINATION_DIR_NAME is set.
#
#   MDD_BUILD_RUST    build and package mdd-rs (default ON). Without cargo the
#                     package is built without it and mdd-run falls back to the
#                     C++ mdd alone, unless MDD_REQUIRE_RUST is ON.
#   MDD_REQUIRE_RUST  fail the configure step when cargo is missing (CI).
#   MDD_RS_GATEWAY    ship mdd-rs.json with "gateway": true (default OFF), i.e.
#                     put the Rust gateway in front of the C++ on this build.

option(MDD_BUILD_RUST "Build and package the Rust backend (mdd-rs)" ON)
option(MDD_REQUIRE_RUST "Fail when cargo is not available" OFF)
option(MDD_RS_GATEWAY "Run the Rust gateway in front of the C++ mdd" OFF)

set(MDD_RS_DIR ${CMAKE_CURRENT_LIST_DIR})

# mdd-run is installed either way: without mdd-rs it simply execs ./mdd.
install(PROGRAMS ${MDD_RS_DIR}/packaging/mdd-run.sh
        DESTINATION ${PACKAGE_DESTINATION_DIR_NAME}
        RENAME mdd-run)

if(MDD_BUILD_RUST)
    find_program(CARGO_EXECUTABLE cargo HINTS $ENV{CARGO_HOME}/bin $ENV{HOME}/.cargo/bin)
    if(NOT CARGO_EXECUTABLE)
        if(MDD_REQUIRE_RUST)
            message(FATAL_ERROR "MDD_REQUIRE_RUST is ON but cargo was not found. The build image "
                    "is older than FD-8356: load fs/docker/x64-opswat-ubuntu.tar.gz "
                    "(scripts/Helper/docker_import_images.sh ../fs/docker) and build again.")
        endif()
        message(WARNING "cargo not found: packaging without mdd-rs (the C++ mdd serves :8081 alone)")
    else()
        set(MDD_RS_TARGET_DIR ${CMAKE_BINARY_DIR}/rust-target)
        set(MDD_RS_BINARY ${MDD_RS_TARGET_DIR}/release/mdd-rs)
        # FD-8446: what the C++ gets from -DQA_BUILD (the QA automation drive serial), mdd-rs
        # gets from its qa_build feature.
        set(MDD_RS_FEATURES)
        if(QA_BUILD)
            set(MDD_RS_FEATURES --features qa_build)
        endif()
        add_custom_target(mdd-rs ALL
            COMMAND ${CARGO_EXECUTABLE} build --release --locked -p mdd-rs ${MDD_RS_FEATURES}
                    --manifest-path ${MDD_RS_DIR}/Cargo.toml
                    --target-dir ${MDD_RS_TARGET_DIR}
            WORKING_DIRECTORY ${MDD_RS_DIR}
            BYPRODUCTS ${MDD_RS_BINARY}
            COMMENT "Building mdd-rs (Rust)"
            USES_TERMINAL)

        # FD-8556: the Rust tests run with the C++ unit tests. `build_linux.sh --unittest`
        # (MDD_TEST) runs `make mdd_ut`, which the umbrella CMakeLists.txt defines before it
        # includes this file; a failing Rust test fails that target, as a failing gtest does.
        # Several of them read the C++ source next to them (registry vs mdd.cpp, the default
        # settings tree, OwnedSections()), so a C++ table changed without its Rust copy fails here.
        if(TARGET mdd_ut)
            add_custom_target(mdd-rs-test
                COMMAND ${CARGO_EXECUTABLE} test --locked --workspace
                        --manifest-path ${MDD_RS_DIR}/Cargo.toml
                        --target-dir ${MDD_RS_TARGET_DIR}
                WORKING_DIRECTORY ${MDD_RS_DIR}
                COMMENT "Testing mdd-rs (Rust)"
                USES_TERMINAL)
            add_dependencies(mdd_ut mdd-rs-test)
        endif()

        if(MDD_RS_GATEWAY)
            set(MDD_RS_GATEWAY_JSON true)
        else()
            set(MDD_RS_GATEWAY_JSON false)
        endif()
        configure_file(${MDD_RS_DIR}/packaging/mdd-rs.json.in ${CMAKE_BINARY_DIR}/mdd-rs.json @ONLY)

        install(PROGRAMS ${MDD_RS_BINARY} DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
        install(FILES ${CMAKE_BINARY_DIR}/mdd-rs.json DESTINATION ${PACKAGE_DESTINATION_DIR_NAME})
        message(STATUS "mdd-rs: packaged, gateway ${MDD_RS_GATEWAY_JSON}, features '${MDD_RS_FEATURES}'")
    endif()
endif()
