# SPDX-License-Identifier: Apache-2.0

# SPDX-FileCopyrightText: 2026 mainstream contributors

# Standalone CPU contract mode until A0 registers this directory in tests/CMakeLists.txt.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(issue_458_contract CXX)
    enable_testing()
endif()
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
get_filename_component(ISSUE458_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME issue_458_contract_oracle COMMAND ${Python3_EXECUTABLE}
                                                ${CMAKE_CURRENT_SOURCE_DIR}/test_contract.py)
add_test(NAME issue_458_hash_pins COMMAND ${Python3_EXECUTABLE}
                                          ${CMAKE_CURRENT_SOURCE_DIR}/test_hash_pins.py)
add_test(NAME issue_458_source_manifest
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/verify_manifest.py
                 ${ISSUE458_REPO})

if(TARGET gstelements_ds3d)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ISSUE458_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
    pkg_check_modules(ISSUE458_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
    add_library(issue458_datamap_probe MODULE datamap_probe.cpp)
    target_compile_features(issue458_datamap_probe PRIVATE cxx_std_17)
    target_compile_definitions(issue458_datamap_probe PRIVATE NDEBUG)
    target_include_directories(issue458_datamap_probe PRIVATE ${ISSUE458_REPO}/includes
                                                              ${ISSUE458_REPO}/src/utils)
    target_link_libraries(issue458_datamap_probe PRIVATE PkgConfig::ISSUE458_GST ${CMAKE_DL_LIBS})
    target_compile_options(issue458_datamap_probe PRIVATE -Wall -Wextra -Werror)

    # CPU syntax only: the released open DS3D header has assert(enum), which requires NDEBUG; no
    # app/device binary is produced by this target.
    add_custom_target(
        issue458_app_syntax
        COMMAND
            ${CMAKE_CXX_COMPILER} -std=c++17 -DNDEBUG -fsyntax-only -I${ISSUE458_REPO}/includes
            -I${ISSUE458_REPO}/src/utils ${ISSUE458_GST_CFLAGS} ${ISSUE458_YAML_CFLAGS}
            ${ISSUE458_REPO}/src/apps/sample_apps/deepstream-lidar-inference-app/deepstream_lidar_infer_main.cpp
        VERBATIM)
    add_test(
        NAME issue_458_amd_acceptance
        COMMAND
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py --probe
            $<TARGET_FILE:issue458_datamap_probe> --manifest
            ${ISSUE458_REPO}/tests/fixtures/issue_458/manifest.json)
    set_tests_properties(issue_458_amd_acceptance PROPERTIES TIMEOUT 1200 SKIP_REGULAR_EXPRESSION
                                                             "^SKIP:" LABELS "hardware;ci-hardware")

    option(ISSUE_458_ENABLE_AMD "Build the #458 lidar app, loader, and AMD acceptance wiring" OFF)
    if(ISSUE_458_ENABLE_AMD)
        set(ISSUE458_APP_DIR
            "${ISSUE458_REPO}/src/apps/sample_apps/deepstream-lidar-inference-app")
        set(ISSUE458_LOADER_DIR "${ISSUE458_REPO}/src/utils/ds3d/dataloader/lidarsource")
        add_library(nvds_lidarfileread SHARED "${ISSUE458_LOADER_DIR}/lidar_file_source_impl.cpp")
        target_compile_features(nvds_lidarfileread PRIVATE cxx_std_17)
        target_compile_definitions(nvds_lidarfileread PRIVATE NDEBUG)
        # Unmodified loader headers warn (unused params, deprecated copy, type limits).
        target_compile_options(nvds_lidarfileread PRIVATE -w)
        target_include_directories(nvds_lidarfileread BEFORE PRIVATE
                                   "${CMAKE_CURRENT_SOURCE_DIR}/cuda_shim" "${ISSUE458_REPO}/includes"
                                   "${ISSUE458_REPO}/src/utils")
        target_link_libraries(nvds_lidarfileread PRIVATE gstelements_ds3d)
        set_target_properties(nvds_lidarfileread PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                            "${CMAKE_BINARY_DIR}/lib")

        add_executable(issue458_lidar_app "${ISSUE458_APP_DIR}/deepstream_lidar_infer_main.cpp")
        target_compile_features(issue458_lidar_app PRIVATE cxx_std_17)
        target_compile_definitions(issue458_lidar_app PRIVATE NDEBUG)
        target_include_directories(issue458_lidar_app PRIVATE "${ISSUE458_REPO}/includes"
                                   "${ISSUE458_REPO}/src/utils")
        target_link_libraries(issue458_lidar_app PRIVATE gstelements_ds3d)
        target_link_options(issue458_lidar_app PRIVATE "LINKER:--export-dynamic")
        add_dependencies(issue458_lidar_app gstnvds3d nvds_lidarfileread)
        set_target_properties(issue458_lidar_app PROPERTIES OUTPUT_NAME deepstream-lidar-inference-app)

        set_tests_properties(
            issue_458_amd_acceptance
            PROPERTIES
                ENVIRONMENT
                "ISSUE458_REAL_APP=$<TARGET_FILE:issue458_lidar_app>;ISSUE458_ACCEPTANCE_CONFIG=${ISSUE458_REPO}/tests/fixtures/issue_458/acceptance_config.yaml;ISSUE458_DATA_LIST=${ISSUE458_REPO}/tests/fixtures/issue_458/lidar_data_list.yaml;ISSUE458_POINTPILLARS_ONNX=${ISSUE458_REPO}/tests/fixtures/issue_458/pointpillars.onnx;ISSUE458_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;ISSUE458_LOADER_DIR=$<TARGET_FILE_DIR:nvds_lidarfileread>"
        )
    endif()
endif()
