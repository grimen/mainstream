# SPDX-License-Identifier: Apache-2.0 SPDX-FileCopyrightText: 2026 mainstream contributors

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.18)
    project(issue459_cpu_contract NONE)
    enable_testing()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE459_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE459_SAMPLE "${ISSUE459_REPO}/src/apps/sample_apps/TritonBackendEnsemble")
add_test(NAME issue459_trace_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                              "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)
add_test(NAME issue459_acceptance COMMAND "${Python3_EXECUTABLE}"
                                          "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py")
set_tests_properties(issue459_acceptance PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)

if(TARGET deepstream-app
   AND TARGET gstnvinferserver
   AND TARGET nvds_meta)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ISSUE459_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 glib-2.0)
    set(ISSUE459_SHIM "${CMAKE_CURRENT_SOURCE_DIR}/triton_shim")
    add_library(
        issue459_triton_backend SHARED
        "${ISSUE459_SAMPLE}/nvds_triton_cpp_custom_backend/src/recommended.cc"
        "${ISSUE459_SHIM}/shim_runtime.cc")
    target_compile_features(issue459_triton_backend PRIVATE cxx_std_17)
    target_include_directories(issue459_triton_backend BEFORE PRIVATE "${ISSUE459_SHIM}")
    target_compile_options(issue459_triton_backend PRIVATE -Wall -Wextra -Werror)
    set_source_files_properties(
        "${ISSUE459_SAMPLE}/nvds_triton_cpp_custom_backend/src/recommended.cc"
        PROPERTIES COMPILE_OPTIONS -w)
    set_target_properties(issue459_triton_backend PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                             "${CMAKE_BINARY_DIR}/lib")

    add_library(
        issue459_processor SHARED
        "${ISSUE459_SAMPLE}/nvdsinferserver_custom_impl_ensemble/nvdsinferserver_custom_process_ensemble.cpp"
    )
    target_compile_features(issue459_processor PRIVATE cxx_std_17)
    target_include_directories(
        issue459_processor PRIVATE "${ISSUE459_REPO}/includes"
                                   "${ISSUE459_REPO}/includes/nvdsinferserver")
    target_link_libraries(issue459_processor PRIVATE nvds_meta PkgConfig::ISSUE459_GST)
    target_compile_options(issue459_processor PRIVATE -w)
    set_target_properties(issue459_processor PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                        "${CMAKE_BINARY_DIR}/lib")

    add_executable(issue459_backend_counts backend_counts.cc)
    target_compile_features(issue459_backend_counts PRIVATE cxx_std_17)
    target_include_directories(issue459_backend_counts PRIVATE "${ISSUE459_SHIM}")
    target_link_libraries(issue459_backend_counts PRIVATE ${CMAKE_DL_LIBS})
    target_compile_options(issue459_backend_counts PRIVATE -Wall -Wextra -Werror)
    add_dependencies(issue459_backend_counts issue459_triton_backend)
    add_test(NAME issue459_backend_counts COMMAND issue459_backend_counts
                                                  $<TARGET_FILE:issue459_triton_backend>)
    set_tests_properties(issue459_backend_counts PROPERTIES TIMEOUT 60)

    add_executable(issue459_probe probe_models.cpp)
    target_compile_features(issue459_probe PRIVATE cxx_std_17)
    target_link_libraries(issue459_probe PRIVATE provider_migraphx ${CMAKE_DL_LIBS})
    target_compile_options(issue459_probe PRIVATE -Wall -Wextra -Werror)

    add_custom_target(
        issue459_runtime ALL DEPENDS deepstream-app gstnvinferserver issue459_triton_backend
                                     issue459_processor issue459_backend_counts issue459_probe)
    add_dependencies(deepstream-app gstnvinferserver)

    set_tests_properties(
        issue459_acceptance
        PROPERTIES
            ENVIRONMENT
            "ISSUE459_DEEPSTREAM_APP=$<TARGET_FILE:deepstream-app>;ISSUE459_TRACE_OBSERVER=${CMAKE_CURRENT_SOURCE_DIR}/observe_ensemble.py;ISSUE459_TRACE_JSON=${CMAKE_BINARY_DIR}/issue459-trace.json;ISSUE459_PRIMARY_MODEL=${ISSUE459_REPO}/tests/fixtures/issue_459/primary.onnx;ISSUE459_VEHICLE_MAKE_MODEL=${ISSUE459_REPO}/tests/fixtures/issue_459/vehicle_make.onnx;ISSUE459_VEHICLE_TYPE_MODEL=${ISSUE459_REPO}/tests/fixtures/issue_459/vehicle_type.onnx;ISSUE459_MEDIA=${ISSUE459_REPO}/tests/fixtures/issue_459/sample_1080p_h264.mp4;ISSUE459_BACKEND_SO=$<TARGET_FILE:issue459_triton_backend>;ISSUE459_PROCESSOR_SO=$<TARGET_FILE:issue459_processor>;ISSUE459_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;MAINSTREAM_MXR_CACHE=${CMAKE_BINARY_DIR}/issue459-mgx-cache"
    )
endif()
