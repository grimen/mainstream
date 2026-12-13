# SPDX-License-Identifier: Apache-2.0

# SPDX-FileCopyrightText: 2026 mainstream contributors

# Standalone CPU contract mode until A0 registers this directory in tests/CMakeLists.txt.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(lidar_inference_contract CXX)
    enable_testing()
endif()
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
get_filename_component(LIDAR_INFERENCE_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME lidar_inference_contract_oracle COMMAND ${Python3_EXECUTABLE}
                                                ${CMAKE_CURRENT_SOURCE_DIR}/test_contract.py)
add_test(NAME lidar_inference_hash_pins COMMAND ${Python3_EXECUTABLE}
                                          ${CMAKE_CURRENT_SOURCE_DIR}/test_hash_pins.py)
add_test(NAME lidar_inference_source_manifest
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/verify_manifest.py
                 ${LIDAR_INFERENCE_REPO})

if(TARGET gstelements_ds3d)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIDAR_INFERENCE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
    pkg_check_modules(LIDAR_INFERENCE_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
    add_library(lidar_inference_datamap_probe MODULE datamap_probe.cpp)
    target_compile_features(lidar_inference_datamap_probe PRIVATE cxx_std_17)
    target_compile_definitions(lidar_inference_datamap_probe PRIVATE NDEBUG)
    target_include_directories(lidar_inference_datamap_probe PRIVATE ${LIDAR_INFERENCE_REPO}/includes
                                                              ${LIDAR_INFERENCE_REPO}/src/utils)
    target_link_libraries(lidar_inference_datamap_probe PRIVATE PkgConfig::LIDAR_INFERENCE_GST ${CMAKE_DL_LIBS})
    target_compile_options(lidar_inference_datamap_probe PRIVATE -Wall -Wextra -Werror)

    # CPU syntax only: the released open DS3D header has assert(enum), which requires NDEBUG; no
    # app/device binary is produced by this target.
    add_custom_target(
        lidar_inference_app_syntax
        COMMAND
            ${CMAKE_CXX_COMPILER} -std=c++17 -DNDEBUG -fsyntax-only -I${LIDAR_INFERENCE_REPO}/includes
            -I${LIDAR_INFERENCE_REPO}/src/utils ${LIDAR_INFERENCE_GST_CFLAGS} ${LIDAR_INFERENCE_YAML_CFLAGS}
            ${LIDAR_INFERENCE_REPO}/src/apps/sample_apps/deepstream-lidar-inference-app/deepstream_lidar_infer_main.cpp
        VERBATIM)
    add_test(
        NAME lidar_inference_amd_acceptance
        COMMAND
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py --probe
            $<TARGET_FILE:lidar_inference_datamap_probe> --manifest
            ${LIDAR_INFERENCE_REPO}/tests/fixtures/lidar_inference/manifest.json)
    set_tests_properties(lidar_inference_amd_acceptance PROPERTIES TIMEOUT 1200 SKIP_REGULAR_EXPRESSION
                                                             "^SKIP:" LABELS "hardware;ci-hardware")

    option(LIDAR_INFERENCE_ENABLE_AMD "Build the lidar app, loader, and AMD acceptance wiring" OFF)
    if(LIDAR_INFERENCE_ENABLE_AMD)
        set(LIDAR_INFERENCE_APP_DIR "${LIDAR_INFERENCE_REPO}/src/apps/sample_apps/deepstream-lidar-inference-app")
        add_executable(lidar_inference_lidar_app "${LIDAR_INFERENCE_APP_DIR}/deepstream_lidar_infer_main.cpp")
        target_compile_features(lidar_inference_lidar_app PRIVATE cxx_std_17)
        target_compile_definitions(lidar_inference_lidar_app PRIVATE NDEBUG)
        target_include_directories(lidar_inference_lidar_app PRIVATE "${LIDAR_INFERENCE_REPO}/includes"
                                                              "${LIDAR_INFERENCE_REPO}/src/utils")
        target_link_libraries(lidar_inference_lidar_app PRIVATE gstelements_ds3d)
        target_link_options(lidar_inference_lidar_app PRIVATE "LINKER:--export-dynamic")
        add_dependencies(lidar_inference_lidar_app gstnvds3d nvds_lidarfileread)
        set_target_properties(lidar_inference_lidar_app PROPERTIES OUTPUT_NAME
                                                            deepstream-lidar-inference-app)

        set_tests_properties(
            lidar_inference_amd_acceptance
            PROPERTIES
                ENVIRONMENT
                "LIDAR_INFERENCE_AMD_ACCEPTANCE=1;LIDAR_INFERENCE_REAL_APP=$<TARGET_FILE:lidar_inference_lidar_app>;LIDAR_INFERENCE_ACCEPTANCE_CONFIG=${LIDAR_INFERENCE_REPO}/tests/fixtures/lidar_inference/acceptance_config.yaml;LIDAR_INFERENCE_DATA_LIST=${LIDAR_INFERENCE_REPO}/tests/fixtures/lidar_inference/lidar_data_list.yaml;LIDAR_INFERENCE_POINTPILLARS_ONNX=${LIDAR_INFERENCE_REPO}/tests/fixtures/lidar_inference/pointpillars.onnx;LIDAR_INFERENCE_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;LIDAR_INFERENCE_LOADER_DIR=$<TARGET_FILE_DIR:nvds_lidarfileread>"
        )
    endif()
endif()
