# SPDX-License-Identifier: Apache-2.0 SPDX-FileCopyrightText: 2026 mainstream contributors CPU
# compile boundary for the unchanged preprocess sample. The AMD ctest is off unless
# ISSUE_453_ENABLE_AMD is set, so CPU CI cannot skip-succeed.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(issue_453_cpu_contract CXX)
    enable_testing()
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE453_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(ISSUE453_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE453_APP
    "${ISSUE453_ROOT}/src/apps/sample_apps/deepstream-preprocess-test/deepstream_preprocess_test.cpp"
)
add_library(issue_453_unmodified_sample_compile OBJECT "${ISSUE453_APP}")
target_include_directories(
    issue_453_unmodified_sample_compile
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${ISSUE453_ROOT}/includes"
            "${ISSUE453_ROOT}/src/gst-plugins/gst-nvdspreprocess/include")
target_link_libraries(issue_453_unmodified_sample_compile PRIVATE PkgConfig::ISSUE453_GST)
set_target_properties(issue_453_unmodified_sample_compile PROPERTIES CXX_STANDARD 17)
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME issue_453_contract COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                         "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
set_tests_properties(issue_453_contract PROPERTIES TIMEOUT 60)

option(ISSUE_453_ENABLE_AMD "Register Issue 453 AMD device acceptance" OFF)
if(ISSUE_453_ENABLE_AMD)
    set(ISSUE453_PRE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvdspreprocess")
    add_library(issue453_custom2d MODULE libcustom2d_preprocess.c)
    target_include_directories(issue453_custom2d PRIVATE "${ISSUE453_PRE}")
    target_compile_options(issue453_custom2d PRIVATE -Wall -Wextra -Werror)
    set_target_properties(
        issue453_custom2d
        PROPERTIES PREFIX ""
                   OUTPUT_NAME "libcustom2d_preprocess"
                   LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/issue453")
    set_source_files_properties("${ISSUE453_APP}" PROPERTIES COMPILE_FLAGS "-w")
    set_source_files_properties("${ISSUE453_ROOT}/tests/apps/test3_multiuri/gst_nvmessage_standin.c"
                                PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
    add_executable(
        issue_453_preprocess_app
        "${ISSUE453_APP}" "${ISSUE453_ROOT}/tests/apps/test3_multiuri/gst_nvmessage_standin.c")
    target_include_directories(issue_453_preprocess_app BEFORE PRIVATE "${ISSUE453_ROOT}/includes")
    target_link_libraries(issue_453_preprocess_app PRIVATE nvds_meta nvdsgst_meta nvbufsurface
                                                           ms_cudart PkgConfig::ISSUE453_GST m)
    target_compile_features(issue_453_preprocess_app PRIVATE cxx_std_17)
    set_target_properties(issue_453_preprocess_app PROPERTIES OUTPUT_NAME
                                                              deepstream-preprocess-test)
    add_dependencies(
        issue_453_preprocess_app
        issue453_custom2d
        gstnvdspreprocess
        gstnvinfer
        gstnvvideoconvert
        gstnvmultistream
        gstnvdsosd
        gstnvmultistreamtiler
        gstnvv4l2dec
        gstnveglglessink)
    add_test(
        NAME issue_453_amd_acceptance
        COMMAND
            ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:issue_453_preprocess_app>" "${ISSUE453_ROOT}"
            "${CMAKE_BINARY_DIR}/gst-plugins" "$<TARGET_FILE:issue453_custom2d>")
    set_tests_properties(
        issue_453_amd_acceptance
        PROPERTIES TIMEOUT
                   600
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
endif()
