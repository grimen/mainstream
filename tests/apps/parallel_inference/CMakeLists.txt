# SPDX-FileCopyrightText: 2026 mainstream contributors SPDX-License-Identifier: Apache-2.0

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(parallel_inference_parallel_inference_contract LANGUAGES CXX)
    include(CTest)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(parallel_inference_contract_verify contract_verify.cpp)
target_compile_options(parallel_inference_contract_verify PRIVATE -Wall -Wextra -Wpedantic -Werror)
set(PARALLEL_INFERENCE_FIXTURES "${CMAKE_CURRENT_LIST_DIR}/../../fixtures/parallel_inference")

if(BUILD_TESTING)
    function(parallel_inference_add_contract_test name contract trace)
        add_test(NAME "parallel_inference.${name}"
                 COMMAND parallel_inference_contract_verify "${PARALLEL_INFERENCE_FIXTURES}/${contract}"
                         "${PARALLEL_INFERENCE_FIXTURES}/${trace}")
    endfunction()

    parallel_inference_add_contract_test(client_accepts_complete_provenance client.contract.tsv
                                client.pass.trace.tsv)
    parallel_inference_add_contract_test(server_accepts_complete_provenance server.contract.tsv
                                server.pass.trace.tsv)
    parallel_inference_add_contract_test(client_rejects_copied_branch client.contract.tsv
                                client.copied-all.fail.trace.tsv)
    set_tests_properties(parallel_inference.client_rejects_copied_branch PROPERTIES WILL_FAIL TRUE)
    parallel_inference_add_contract_test(client_rejects_missing_provenance client.contract.tsv
                                client.missing.fail.trace.tsv)
    set_tests_properties(parallel_inference.client_rejects_missing_provenance PROPERTIES WILL_FAIL TRUE)
    parallel_inference_add_contract_test(client_rejects_stale_frame client.contract.tsv
                                client.stale-frame.fail.trace.tsv)
    set_tests_properties(parallel_inference.client_rejects_stale_frame PROPERTIES WILL_FAIL TRUE)
    parallel_inference_add_contract_test(client_rejects_missing_eos client.contract.tsv
                                client.no-eos.fail.trace.tsv)
    set_tests_properties(parallel_inference.client_rejects_missing_eos PROPERTIES WILL_FAIL TRUE)
    parallel_inference_add_contract_test(client_rejects_multiple_outputs client.contract.tsv
                                client.multiple-outputs.fail.trace.tsv)
    set_tests_properties(parallel_inference.client_rejects_multiple_outputs PROPERTIES WILL_FAIL TRUE)
    parallel_inference_add_contract_test(server_rejects_wrong_source server.contract.tsv
                                server.wrong-source.fail.trace.tsv)
    set_tests_properties(parallel_inference.server_rejects_wrong_source PROPERTIES WILL_FAIL TRUE)

    find_program(SHA256SUM_EXECUTABLE sha256sum REQUIRED)
    add_test(NAME parallel_inference.fixture_hashes
             COMMAND "${CMAKE_COMMAND}" -E chdir "${PARALLEL_INFERENCE_FIXTURES}" "${SHA256SUM_EXECUTABLE}"
                     --check SHA256SUMS)
    add_test(
        NAME parallel_inference.contract_assets
        COMMAND "${CMAKE_CURRENT_LIST_DIR}/verify_contract_assets.sh"
                "${PARALLEL_INFERENCE_FIXTURES}/client.contract.tsv" "${CMAKE_CURRENT_LIST_DIR}/../../..")
    add_test(
        NAME parallel_inference.rejects_bad_asset_hash
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_contract_assets.sh"
            "${PARALLEL_INFERENCE_FIXTURES}/client.bad-hash.contract.tsv"
            "${CMAKE_CURRENT_LIST_DIR}/../../..")
    set_tests_properties(parallel_inference.rejects_bad_asset_hash PROPERTIES WILL_FAIL TRUE)
    add_test(
        NAME parallel_inference.hardware_template_requires_hashes
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_contract_assets.sh"
            "${PARALLEL_INFERENCE_FIXTURES}/client.hardware.contract.tsv.example"
            "${CMAKE_CURRENT_LIST_DIR}/../../..")
    set_tests_properties(parallel_inference.hardware_template_requires_hashes
                         PROPERTIES PASS_REGULAR_EXPRESSION "has invalid SHA-256")
    add_test(NAME parallel_inference.sample_topology
             COMMAND "${CMAKE_CURRENT_LIST_DIR}/verify_sample_topology.sh"
                     "${CMAKE_CURRENT_LIST_DIR}/../../..")
    add_test(
        NAME parallel_inference.hardware_runner_is_fail_closed
        COMMAND
            "${CMAKE_COMMAND}" -E env --unset=MAINSTREAM_PARALLEL_INFERENCE_HARDWARE_ACCEPTANCE
            "${CMAKE_CURRENT_LIST_DIR}/run_hardware_acceptance.sh" tritonclient /does/not/exist
            /does/not/exist "${PARALLEL_INFERENCE_FIXTURES}/client.contract.tsv" /does/not/exist
            /does/not/exist)
    set_tests_properties(parallel_inference.hardware_runner_is_fail_closed PROPERTIES WILL_FAIL TRUE)
    add_test(
        NAME parallel_inference.hardware_runner_rejects_fixture_contract
        COMMAND
            "${CMAKE_COMMAND}" -E env
            MAINSTREAM_PARALLEL_INFERENCE_HARDWARE_ACCEPTANCE=I_UNDERSTAND_THIS_RUN_USES_HARDWARE
            "${CMAKE_CURRENT_LIST_DIR}/run_hardware_acceptance.sh" tritonclient /does/not/exist
            /does/not/exist "${PARALLEL_INFERENCE_FIXTURES}/client.contract.tsv" /does/not/exist
            /does/not/exist)
    set_tests_properties(
        parallel_inference.hardware_runner_rejects_fixture_contract
        PROPERTIES PASS_REGULAR_EXPRESSION "requires a fully pinned mode=hardware contract")

    set(PARALLEL_INFERENCE_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
    set(PARALLEL_INFERENCE_CLIENT_CONFIG
        "${PARALLEL_INFERENCE_REPO_ROOT}/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/configs/apps/bodypose_yolo/source4_1080p_dec_parallel_infer.yml"
    )
    add_test(
        NAME parallel_inference.hardware_binding_rejects_fixture_assets
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_hardware_binding.py"
            "${PARALLEL_INFERENCE_FIXTURES}/client.hardware-fixture.fail.contract.tsv"
            "${PARALLEL_INFERENCE_REPO_ROOT}" "${PARALLEL_INFERENCE_CLIENT_CONFIG}" "${PARALLEL_INFERENCE_REPO_ROOT}")
    set_tests_properties(parallel_inference.hardware_binding_rejects_fixture_assets
                         PROPERTIES PASS_REGULAR_EXPRESSION "fixture/synthetic model is forbidden")
    add_test(
        NAME parallel_inference.hardware_binding_rejects_unrelated_models
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_hardware_binding.py"
            "${PARALLEL_INFERENCE_FIXTURES}/client.unrelated-model.fail.contract.tsv"
            "${PARALLEL_INFERENCE_REPO_ROOT}" "${PARALLEL_INFERENCE_CLIENT_CONFIG}" "${PARALLEL_INFERENCE_REPO_ROOT}")
    set_tests_properties(
        parallel_inference.hardware_binding_rejects_unrelated_models
        PROPERTIES PASS_REGULAR_EXPRESSION "contract models do not equal transitive loaded models")
    set(PARALLEL_INFERENCE_STALE_RESULTS "${CMAKE_CURRENT_BINARY_DIR}/stale-hardware-results")
    file(MAKE_DIRECTORY "${PARALLEL_INFERENCE_STALE_RESULTS}")
    add_test(
        NAME parallel_inference.hardware_runner_rejects_stale_results
        COMMAND
            "${CMAKE_COMMAND}" -E env
            MAINSTREAM_PARALLEL_INFERENCE_HARDWARE_ACCEPTANCE=I_UNDERSTAND_THIS_RUN_USES_HARDWARE
            PARALLEL_INFERENCE_RESULTS_DIR=${PARALLEL_INFERENCE_STALE_RESULTS}
            "${CMAKE_CURRENT_LIST_DIR}/run_hardware_acceptance.sh" tritonclient /does/not/exist
            "${PARALLEL_INFERENCE_CLIENT_CONFIG}"
            "${PARALLEL_INFERENCE_FIXTURES}/client.hardware.contract.tsv.example" "${PARALLEL_INFERENCE_REPO_ROOT}"
            /does/not/exist)
    set_tests_properties(parallel_inference.hardware_runner_rejects_stale_results
                         PROPERTIES PASS_REGULAR_EXPRESSION "refusing stale evidence directory")
    add_test(NAME parallel_inference.plugin_binary_evidence_mutations
             COMMAND "${CMAKE_CURRENT_LIST_DIR}/test_plugin_evidence.sh"
                     "${CMAKE_CURRENT_BINARY_DIR}")
endif()

# Registered AMD acceptance. CPU configures keep the skip test. The app sources are the unmodified
# parallel-infer sample plus the common app sources it links.
option(PARALLEL_INFERENCE_ENABLE_AMD "Register AMD parallel-inference acceptance" OFF)
if(PARALLEL_INFERENCE_ENABLE_AMD)
    if(NOT TARGET gstnvinfer
       OR NOT TARGET gstnvinferserver
       OR NOT TARGET nvdsgst_meta)
        message(FATAL_ERROR "PARALLEL_INFERENCE_ENABLE_AMD requires the mainstream src build")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(
        PARALLEL_INFERENCE_GST
        REQUIRED
        IMPORTED_TARGET
        gstreamer-1.0
        gstreamer-video-1.0
        gstreamer-rtsp-1.0
        gstreamer-rtsp-server-1.0
        x11
        json-glib-1.0
        yaml-cpp)
    get_filename_component(PARALLEL_INFERENCE_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(PARALLEL_INFERENCE_APP_DIR
        "${PARALLEL_INFERENCE_REPO_ROOT}/examples/nvidia/deepstream_reference_apps/deepstream_parallel_inference_app/tritonclient/sample/apps/deepstream-parallel-infer"
    )
    set(PARALLEL_INFERENCE_COMMON "${PARALLEL_INFERENCE_REPO_ROOT}/src/apps/common")
    file(GLOB PARALLEL_INFERENCE_COMMON_C CONFIGURE_DEPENDS "${PARALLEL_INFERENCE_COMMON}/src/*.c")
    file(GLOB PARALLEL_INFERENCE_COMMON_YAML CONFIGURE_DEPENDS "${PARALLEL_INFERENCE_COMMON}/src/deepstream-yaml/*.cpp")
    add_executable(
        parallel_inference_parallel_infer
        "${PARALLEL_INFERENCE_APP_DIR}/deepstream_parallel_infer_app.cpp"
        "${PARALLEL_INFERENCE_APP_DIR}/deepstream_parallel_infer_config_parser.cpp" ${PARALLEL_INFERENCE_COMMON_C}
        ${PARALLEL_INFERENCE_COMMON_YAML})
    target_include_directories(
        parallel_inference_parallel_infer BEFORE
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${PARALLEL_INFERENCE_APP_DIR}" "${PARALLEL_INFERENCE_COMMON}/includes"
                "${PARALLEL_INFERENCE_REPO_ROOT}/includes")
    target_compile_definitions(parallel_inference_parallel_infer PRIVATE _GNU_SOURCE)
    # SHELL: keeps -include grouped with its header. A bare -include is de-duplicated against
    # src/CMakeLists.txt's -include stdbool.h, which leaves stdlib.h as a second input file.
    target_compile_options(
        parallel_inference_parallel_infer
        PRIVATE $<$<COMPILE_LANGUAGE:C>:-w> $<$<COMPILE_LANGUAGE:C>:-std=gnu11>
                "$<$<COMPILE_LANGUAGE:C>:SHELL:-include stdlib.h>" $<$<COMPILE_LANGUAGE:CXX>:-w>
                $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>)
    target_link_libraries(
        parallel_inference_parallel_infer
        PRIVATE PkgConfig::PARALLEL_INFERENCE_GST
                gst_helper
                nvdsgst_meta
                nvds_meta
                gstelements_nvdssr
                nvds_msgbroker
                nvbufsurface
                ms_cudart
                m
                dl)
    set_target_properties(parallel_inference_parallel_infer PROPERTIES OUTPUT_NAME deepstream-parallel-infer)
    add_dependencies(
        parallel_inference_parallel_infer
        gstnvinfer
        gstnvinferserver
        gstnvdsmetamux
        gstnvmultistream
        gstnvdsosd
        gstnvmultistreamtiler
        gstnvvideoconvert
        gstnvurisrcbin
        gstnvv4l2dec
        gstnvv4l2enc
        gstnvtracker
        gstnvdsanalytics
        gstnvmsgconv
        gstnvmsgbroker)

    add_library(parallel_inference_yolo_parser SHARED "${CMAKE_CURRENT_SOURCE_DIR}/yolo_parser.cpp")
    target_include_directories(parallel_inference_yolo_parser BEFORE
                               PRIVATE "${PARALLEL_INFERENCE_REPO_ROOT}/src/libs/gstelements/nvinfer"
                                       "${PARALLEL_INFERENCE_REPO_ROOT}/includes")
    target_compile_options(parallel_inference_yolo_parser PRIVATE -w)
    target_compile_features(parallel_inference_yolo_parser PRIVATE cxx_std_17)
    set_target_properties(parallel_inference_yolo_parser PROPERTIES OUTPUT_NAME nvdsinfer_custom_impl_Yolo)

    add_test(
        NAME parallel_inference_amd_acceptance
        COMMAND
            "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh"
            "$<TARGET_FILE:parallel_inference_parallel_infer>"
            "$<TARGET_FILE:parallel_inference_contract_verify>" "$<TARGET_FILE:parallel_inference_yolo_parser>"
            "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(
        parallel_inference_amd_acceptance
        PROPERTIES TIMEOUT
                   1200
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "PARALLEL_INFERENCE_ENABLE_AMD=1")
else()
    add_test(NAME parallel_inference_amd_acceptance
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh")
    set_tests_properties(
        parallel_inference_amd_acceptance
        PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP: AMD parallel-inference acceptance" TIMEOUT
                   60)
endif()
