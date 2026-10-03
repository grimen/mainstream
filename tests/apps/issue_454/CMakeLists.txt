# SPDX-License-Identifier: Apache-2.0 SPDX-FileCopyrightText: 2026 mainstream contributors

# Standalone CPU oracle mode remains available until A0 registers this directory in shared
# tests/CMakeLists.txt, which packet 454 does not own.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(issue_454_contract C)
    enable_testing()
endif()
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
get_filename_component(ISSUE454_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME issue_454_contract_oracle COMMAND ${Python3_EXECUTABLE}
                                                ${CMAKE_CURRENT_SOURCE_DIR}/test_contract.py)
add_test(NAME issue_454_fixture_manifest
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/verify_manifest.py
                 ${ISSUE454_REPO}/tests/fixtures/issue_454/manifest.json)

# Builds and launches the unmodified app. Off in the CPU gate so it cannot SKIP.
option(ISSUE_454_ENABLE_AMD "Register Issue 454 AMD device acceptance" OFF)
if(ISSUE_454_ENABLE_AMD)
    add_test(NAME issue_454_amd_accept
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/harness.py
                     gpu-accept --build ${CMAKE_BINARY_DIR})
    set_tests_properties(issue_454_amd_accept PROPERTIES TIMEOUT 900
                         ENVIRONMENT "ISSUE_454_ALLOW_GPU=1"
                         WORKING_DIRECTORY ${ISSUE454_REPO}
                         RUN_SERIAL TRUE)
endif()
