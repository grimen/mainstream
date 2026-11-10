# SPDX-FileCopyrightText: 2026 mainstream contributors SPDX-License-Identifier: Apache-2.0

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(issue_462_parallel_inference_contract LANGUAGES CXX)
    include(CTest)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(issue_462_contract_verify contract_verify.cpp)
target_compile_options(issue_462_contract_verify PRIVATE -Wall -Wextra -Wpedantic -Werror)
set(ISSUE_462_FIXTURES "${CMAKE_CURRENT_LIST_DIR}/../../fixtures/issue_462")

if(BUILD_TESTING)
    function(issue_462_add_contract_test name contract trace)
        add_test(NAME "issue_462.${name}"
                 COMMAND issue_462_contract_verify "${ISSUE_462_FIXTURES}/${contract}"
                         "${ISSUE_462_FIXTURES}/${trace}")
    endfunction()

    issue_462_add_contract_test(client_accepts_complete_provenance client.contract.tsv
                                client.pass.trace.tsv)
    issue_462_add_contract_test(server_accepts_complete_provenance server.contract.tsv
                                server.pass.trace.tsv)
    issue_462_add_contract_test(client_rejects_copied_branch client.contract.tsv
                                client.copied-all.fail.trace.tsv)
    set_tests_properties(issue_462.client_rejects_copied_branch PROPERTIES WILL_FAIL TRUE)
    issue_462_add_contract_test(client_rejects_missing_provenance client.contract.tsv
                                client.missing.fail.trace.tsv)
    set_tests_properties(issue_462.client_rejects_missing_provenance PROPERTIES WILL_FAIL TRUE)
    issue_462_add_contract_test(client_rejects_stale_frame client.contract.tsv
                                client.stale-frame.fail.trace.tsv)
    set_tests_properties(issue_462.client_rejects_stale_frame PROPERTIES WILL_FAIL TRUE)
    issue_462_add_contract_test(client_rejects_missing_eos client.contract.tsv
                                client.no-eos.fail.trace.tsv)
    set_tests_properties(issue_462.client_rejects_missing_eos PROPERTIES WILL_FAIL TRUE)
    issue_462_add_contract_test(client_rejects_multiple_outputs client.contract.tsv
                                client.multiple-outputs.fail.trace.tsv)
    set_tests_properties(issue_462.client_rejects_multiple_outputs PROPERTIES WILL_FAIL TRUE)
    issue_462_add_contract_test(server_rejects_wrong_source server.contract.tsv
                                server.wrong-source.fail.trace.tsv)
    set_tests_properties(issue_462.server_rejects_wrong_source PROPERTIES WILL_FAIL TRUE)

    find_program(SHA256SUM_EXECUTABLE sha256sum REQUIRED)
    add_test(NAME issue_462.fixture_hashes
             COMMAND "${CMAKE_COMMAND}" -E chdir "${ISSUE_462_FIXTURES}" "${SHA256SUM_EXECUTABLE}"
                     --check SHA256SUMS)
    add_test(
        NAME issue_462.contract_assets
        COMMAND "${CMAKE_CURRENT_LIST_DIR}/verify_contract_assets.sh"
                "${ISSUE_462_FIXTURES}/client.contract.tsv" "${CMAKE_CURRENT_LIST_DIR}/../../..")
    add_test(
        NAME issue_462.rejects_bad_asset_hash
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_contract_assets.sh"
            "${ISSUE_462_FIXTURES}/client.bad-hash.contract.tsv"
            "${CMAKE_CURRENT_LIST_DIR}/../../..")
    set_tests_properties(issue_462.rejects_bad_asset_hash PROPERTIES WILL_FAIL TRUE)
    add_test(
        NAME issue_462.hardware_template_requires_hashes
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_contract_assets.sh"
            "${ISSUE_462_FIXTURES}/client.hardware.contract.tsv.example"
            "${CMAKE_CURRENT_LIST_DIR}/../../..")
    set_tests_properties(issue_462.hardware_template_requires_hashes
                         PROPERTIES PASS_REGULAR_EXPRESSION "has invalid SHA-256")
    add_test(NAME issue_462.sample_topology
             COMMAND "${CMAKE_CURRENT_LIST_DIR}/verify_sample_topology.sh"
                     "${CMAKE_CURRENT_LIST_DIR}/../../..")
    add_test(
        NAME issue_462.hardware_runner_is_fail_closed
        COMMAND
            "${CMAKE_COMMAND}" -E env --unset=MAINSTREAM_ISSUE_462_HARDWARE_ACCEPTANCE
            "${CMAKE_CURRENT_LIST_DIR}/run_hardware_acceptance.sh" tritonclient /does/not/exist
            /does/not/exist "${ISSUE_462_FIXTURES}/client.contract.tsv" /does/not/exist
            /does/not/exist)
    set_tests_properties(issue_462.hardware_runner_is_fail_closed PROPERTIES WILL_FAIL TRUE)
    add_test(
        NAME issue_462.hardware_runner_rejects_fixture_contract
        COMMAND
            "${CMAKE_COMMAND}" -E env
            MAINSTREAM_ISSUE_462_HARDWARE_ACCEPTANCE=I_UNDERSTAND_THIS_RUN_USES_HARDWARE
            "${CMAKE_CURRENT_LIST_DIR}/run_hardware_acceptance.sh" tritonclient /does/not/exist
            /does/not/exist "${ISSUE_462_FIXTURES}/client.contract.tsv" /does/not/exist
            /does/not/exist)
    set_tests_properties(
        issue_462.hardware_runner_rejects_fixture_contract
        PROPERTIES PASS_REGULAR_EXPRESSION "requires a fully pinned mode=hardware contract")

    set(ISSUE_462_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
    set(ISSUE_462_CLIENT_CONFIG
        "${ISSUE_462_REPO_ROOT}/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/configs/apps/bodypose_yolo/source4_1080p_dec_parallel_infer.yml"
    )
    add_test(
        NAME issue_462.hardware_binding_rejects_fixture_assets
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_hardware_binding.py"
            "${ISSUE_462_FIXTURES}/client.hardware-fixture.fail.contract.tsv"
            "${ISSUE_462_REPO_ROOT}" "${ISSUE_462_CLIENT_CONFIG}" "${ISSUE_462_REPO_ROOT}")
    set_tests_properties(issue_462.hardware_binding_rejects_fixture_assets
                         PROPERTIES PASS_REGULAR_EXPRESSION "fixture/synthetic model is forbidden")
    add_test(
        NAME issue_462.hardware_binding_rejects_unrelated_models
        COMMAND
            "${CMAKE_CURRENT_LIST_DIR}/verify_hardware_binding.py"
            "${ISSUE_462_FIXTURES}/client.unrelated-model.fail.contract.tsv"
            "${ISSUE_462_REPO_ROOT}" "${ISSUE_462_CLIENT_CONFIG}" "${ISSUE_462_REPO_ROOT}")
    set_tests_properties(
        issue_462.hardware_binding_rejects_unrelated_models
        PROPERTIES PASS_REGULAR_EXPRESSION "contract models do not equal transitive loaded models")
    set(ISSUE_462_STALE_RESULTS "${CMAKE_CURRENT_BINARY_DIR}/stale-hardware-results")
    file(MAKE_DIRECTORY "${ISSUE_462_STALE_RESULTS}")
    add_test(
        NAME issue_462.hardware_runner_rejects_stale_results
        COMMAND
            "${CMAKE_COMMAND}" -E env
            MAINSTREAM_ISSUE_462_HARDWARE_ACCEPTANCE=I_UNDERSTAND_THIS_RUN_USES_HARDWARE
            ISSUE_462_RESULTS_DIR=${ISSUE_462_STALE_RESULTS}
            "${CMAKE_CURRENT_LIST_DIR}/run_hardware_acceptance.sh" tritonclient /does/not/exist
            "${ISSUE_462_CLIENT_CONFIG}"
            "${ISSUE_462_FIXTURES}/client.hardware.contract.tsv.example" "${ISSUE_462_REPO_ROOT}"
            /does/not/exist)
    set_tests_properties(issue_462.hardware_runner_rejects_stale_results
                         PROPERTIES PASS_REGULAR_EXPRESSION "refusing stale evidence directory")
    add_test(NAME issue_462.plugin_binary_evidence_mutations
             COMMAND "${CMAKE_CURRENT_LIST_DIR}/test_plugin_evidence.sh"
                     "${CMAKE_CURRENT_BINARY_DIR}")
endif()

# Registered AMD acceptance. CPU configures keep the skip test. The app sources are the unmodified
# parallel-infer sample plus the common app sources it links.
option(ISSUE_462_ENABLE_AMD "Register Issue 462 AMD parallel-inference acceptance" OFF)
if(ISSUE_462_ENABLE_AMD)
    if(NOT TARGET gstnvinfer
       OR NOT TARGET gstnvinferserver
       OR NOT TARGET nvdsgst_meta)
        message(FATAL_ERROR "ISSUE_462_ENABLE_AMD requires the mainstream src build")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(
        ISSUE462_GST
        REQUIRED
        IMPORTED_TARGET
        gstreamer-1.0
        gstreamer-video-1.0
        gstreamer-rtsp-1.0
        gstreamer-rtsp-server-1.0
        x11
        json-glib-1.0
        yaml-cpp)
    get_filename_component(ISSUE462_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(ISSUE462_APP_DIR
        "${ISSUE462_REPO_ROOT}/examples/nvidia/deepstream_reference_apps/deepstream_parallel_inference_app/tritonclient/sample/apps/deepstream-parallel-infer"
    )
    set(ISSUE462_COMMON "${ISSUE462_REPO_ROOT}/src/apps/common")
    file(GLOB ISSUE462_COMMON_C CONFIGURE_DEPENDS "${ISSUE462_COMMON}/src/*.c")
    file(GLOB ISSUE462_COMMON_YAML CONFIGURE_DEPENDS "${ISSUE462_COMMON}/src/deepstream-yaml/*.cpp")
    add_executable(
        issue_462_parallel_infer
        "${ISSUE462_APP_DIR}/deepstream_parallel_infer_app.cpp"
        "${ISSUE462_APP_DIR}/deepstream_parallel_infer_config_parser.cpp" ${ISSUE462_COMMON_C}
        ${ISSUE462_COMMON_YAML})
    target_include_directories(
        issue_462_parallel_infer BEFORE
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${ISSUE462_APP_DIR}" "${ISSUE462_COMMON}/includes"
                "${ISSUE462_REPO_ROOT}/includes")
    target_compile_definitions(issue_462_parallel_infer PRIVATE _GNU_SOURCE)
    # SHELL: keeps -include grouped with its header. A bare -include is de-duplicated against
    # src/CMakeLists.txt's -include stdbool.h, which leaves stdlib.h as a second input file.
    target_compile_options(
        issue_462_parallel_infer
        PRIVATE $<$<COMPILE_LANGUAGE:C>:-w> $<$<COMPILE_LANGUAGE:C>:-std=gnu11>
                "$<$<COMPILE_LANGUAGE:C>:SHELL:-include stdlib.h>" $<$<COMPILE_LANGUAGE:CXX>:-w>
                $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>)
    target_link_libraries(
        issue_462_parallel_infer
        PRIVATE PkgConfig::ISSUE462_GST
                gst_helper
                nvdsgst_meta
                nvds_meta
                gstelements_nvdssr
                nvds_msgbroker
                nvbufsurface
                ms_cudart
                m
                dl)
    set_target_properties(issue_462_parallel_infer PROPERTIES OUTPUT_NAME deepstream-parallel-infer)
    add_dependencies(
        issue_462_parallel_infer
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

    add_library(issue_462_yolo_parser SHARED "${CMAKE_CURRENT_SOURCE_DIR}/yolo_parser.cpp")
    target_include_directories(issue_462_yolo_parser BEFORE
                               PRIVATE "${ISSUE462_REPO_ROOT}/src/libs/gstelements/nvinfer"
                                       "${ISSUE462_REPO_ROOT}/includes")
    target_compile_options(issue_462_yolo_parser PRIVATE -w)
    target_compile_features(issue_462_yolo_parser PRIVATE cxx_std_17)
    set_target_properties(issue_462_yolo_parser PROPERTIES OUTPUT_NAME nvdsinfer_custom_impl_Yolo)

    add_test(
        NAME issue_462_amd_acceptance
        COMMAND
            "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh"
            "$<TARGET_FILE:issue_462_parallel_infer>"
            "$<TARGET_FILE:issue_462_contract_verify>" "$<TARGET_FILE:issue_462_yolo_parser>"
            "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(
        issue_462_amd_acceptance
        PROPERTIES TIMEOUT
                   1200
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "ISSUE_462_ENABLE_AMD=1")
else()
    add_test(NAME issue_462_amd_acceptance
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh")
    set_tests_properties(
        issue_462_amd_acceptance
        PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP: #462 AMD parallel-inference acceptance" TIMEOUT
                   60)
endif()
