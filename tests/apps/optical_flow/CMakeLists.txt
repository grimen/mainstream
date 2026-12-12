# SPDX-License-Identifier: Apache-2.0 SPDX-FileCopyrightText: 2026 mainstream contributors

# Standalone CPU oracle mode remains available until A0 registers this directory in shared
# tests/CMakeLists.txt, which this directory does not own.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(optical_flow_contract C)
    enable_testing()
endif()
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
get_filename_component(OPTICAL_FLOW_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME optical_flow_contract_oracle COMMAND ${Python3_EXECUTABLE}
                                                ${CMAKE_CURRENT_SOURCE_DIR}/test_contract.py)
add_test(NAME optical_flow_fixture_manifest
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/verify_manifest.py
                 ${OPTICAL_FLOW_REPO}/tests/fixtures/optical_flow/manifest.json)

# Builds and launches the unmodified app. Off in the CPU gate so it cannot SKIP.
option(OPTICAL_FLOW_ENABLE_AMD "Register AMD device acceptance" OFF)
if(OPTICAL_FLOW_ENABLE_AMD)
    add_test(NAME optical_flow_amd_accept
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/harness.py
                     gpu-accept --build ${CMAKE_BINARY_DIR})
    set_tests_properties(optical_flow_amd_accept PROPERTIES TIMEOUT 900
                         ENVIRONMENT "OPTICAL_FLOW_ALLOW_GPU=1"
                         WORKING_DIRECTORY ${OPTICAL_FLOW_REPO}
                         RUN_SERIAL TRUE)
    mainstream_archive_link_env(optical_flow_amd_accept)
else()
    mainstream_opt_in_tests(OPTICAL_FLOW_ENABLE_AMD optical_flow_amd_accept)
endif()
