# SPDX-License-Identifier: Apache-2.0 SPDX-FileCopyrightText: 2026 mainstream contributors

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.18)
    project(triton_ensemble_cpu_contract NONE)
    enable_testing()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(TRITON_ENSEMBLE_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TRITON_ENSEMBLE_SAMPLE "${TRITON_ENSEMBLE_REPO}/src/apps/sample_apps/TritonBackendEnsemble")
add_test(NAME triton_ensemble_trace_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                              "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)
add_test(NAME triton_ensemble_acceptance COMMAND "${Python3_EXECUTABLE}"
                                          "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py")
set_tests_properties(triton_ensemble_acceptance PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)

if(TARGET deepstream-app
   AND TARGET gstnvinferserver
   AND TARGET nvds_meta)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(TRITON_ENSEMBLE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 glib-2.0)
    set(TRITON_ENSEMBLE_SHIM "${CMAKE_CURRENT_SOURCE_DIR}/triton_shim")
    add_library(
        triton_ensemble_triton_backend SHARED
        "${TRITON_ENSEMBLE_SAMPLE}/nvds_triton_cpp_custom_backend/src/recommended.cc"
        "${TRITON_ENSEMBLE_SHIM}/shim_runtime.cc")
    target_compile_features(triton_ensemble_triton_backend PRIVATE cxx_std_17)
    target_include_directories(triton_ensemble_triton_backend BEFORE PRIVATE "${TRITON_ENSEMBLE_SHIM}")
    target_compile_options(triton_ensemble_triton_backend PRIVATE -Wall -Wextra -Werror)
    set_source_files_properties(
        "${TRITON_ENSEMBLE_SAMPLE}/nvds_triton_cpp_custom_backend/src/recommended.cc"
        PROPERTIES COMPILE_OPTIONS -w)
    set_target_properties(triton_ensemble_triton_backend PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                             "${CMAKE_BINARY_DIR}/lib")

    add_library(
        triton_ensemble_processor SHARED
        "${TRITON_ENSEMBLE_SAMPLE}/nvdsinferserver_custom_impl_ensemble/nvdsinferserver_custom_process_ensemble.cpp"
    )
    target_compile_features(triton_ensemble_processor PRIVATE cxx_std_17)
    target_include_directories(
        triton_ensemble_processor PRIVATE "${TRITON_ENSEMBLE_REPO}/includes"
                                   "${TRITON_ENSEMBLE_REPO}/includes/nvdsinferserver")
    target_link_libraries(triton_ensemble_processor PRIVATE nvds_meta PkgConfig::TRITON_ENSEMBLE_GST)
    target_compile_options(triton_ensemble_processor PRIVATE -w)
    set_target_properties(triton_ensemble_processor PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                        "${CMAKE_BINARY_DIR}/lib")
    # The acceptance manifest pins both libraries' SHA-256.
    mainstream_reproducible_artifact(triton_ensemble_triton_backend triton_ensemble_processor)

    add_executable(triton_ensemble_backend_counts backend_counts.cc)
    target_compile_features(triton_ensemble_backend_counts PRIVATE cxx_std_17)
    target_include_directories(triton_ensemble_backend_counts PRIVATE "${TRITON_ENSEMBLE_SHIM}")
    target_link_libraries(triton_ensemble_backend_counts PRIVATE ${CMAKE_DL_LIBS})
    target_compile_options(triton_ensemble_backend_counts PRIVATE -Wall -Wextra -Werror)
    add_dependencies(triton_ensemble_backend_counts triton_ensemble_triton_backend)
    add_test(NAME triton_ensemble_backend_counts COMMAND triton_ensemble_backend_counts
                                                  $<TARGET_FILE:triton_ensemble_triton_backend>)
    set_tests_properties(triton_ensemble_backend_counts PROPERTIES TIMEOUT 60)

    add_executable(triton_ensemble_probe probe_models.cpp)
    target_compile_features(triton_ensemble_probe PRIVATE cxx_std_17)
    target_link_libraries(triton_ensemble_probe PRIVATE provider_migraphx ${CMAKE_DL_LIBS})
    target_compile_options(triton_ensemble_probe PRIVATE -Wall -Wextra -Werror)

    add_custom_target(
        triton_ensemble_runtime ALL DEPENDS deepstream-app gstnvinferserver triton_ensemble_triton_backend
                                     triton_ensemble_processor triton_ensemble_backend_counts triton_ensemble_probe)
    add_dependencies(deepstream-app gstnvinferserver)

    set_tests_properties(
        triton_ensemble_acceptance
        PROPERTIES
            ENVIRONMENT
            "TRITON_ENSEMBLE_DEEPSTREAM_APP=$<TARGET_FILE:deepstream-app>;TRITON_ENSEMBLE_TRACE_OBSERVER=${CMAKE_CURRENT_SOURCE_DIR}/observe_ensemble.py;TRITON_ENSEMBLE_TRACE_JSON=${CMAKE_BINARY_DIR}/triton_ensemble-trace.json;TRITON_ENSEMBLE_PRIMARY_MODEL=${TRITON_ENSEMBLE_REPO}/tests/fixtures/triton_ensemble/primary.onnx;TRITON_ENSEMBLE_VEHICLE_MAKE_MODEL=${TRITON_ENSEMBLE_REPO}/tests/fixtures/triton_ensemble/vehicle_make.onnx;TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL=${TRITON_ENSEMBLE_REPO}/tests/fixtures/triton_ensemble/vehicle_type.onnx;TRITON_ENSEMBLE_MEDIA=${TRITON_ENSEMBLE_REPO}/tests/fixtures/triton_ensemble/sample_1080p_h264.mp4;TRITON_ENSEMBLE_BACKEND_SO=$<TARGET_FILE:triton_ensemble_triton_backend>;TRITON_ENSEMBLE_PROCESSOR_SO=$<TARGET_FILE:triton_ensemble_processor>;TRITON_ENSEMBLE_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;MAINSTREAM_MXR_CACHE=${CMAKE_BINARY_DIR}/triton_ensemble-mgx-cache"
    )
    # run_acceptance.py refuses an existing trace (stale capture); the previous
    # run's trace is removed first so the test can run again in this build.
    add_test(NAME triton_ensemble_trace_reset
             COMMAND ${CMAKE_COMMAND} -E rm -f "${CMAKE_BINARY_DIR}/triton_ensemble-trace.json")
    set_tests_properties(triton_ensemble_trace_reset PROPERTIES FIXTURES_SETUP triton_ensemble_trace)
    set_tests_properties(triton_ensemble_acceptance PROPERTIES FIXTURES_REQUIRED triton_ensemble_trace)
endif()
