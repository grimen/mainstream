if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(issue_465_cpu_contract C)
    enable_testing()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-allocators-1.0)

add_library(issue_465_probe SHARED ipc_sr_probe.c)
target_link_libraries(issue_465_probe PRIVATE PkgConfig::GST dl)
target_compile_options(issue_465_probe PRIVATE -Wall -Wextra -Werror)
set_target_properties(issue_465_probe PROPERTIES PREFIX "")

set(FIXTURE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../fixtures/issue_465")
get_filename_component(ISSUE465_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(ISSUE465_APP
    "${ISSUE465_ROOT}/examples/nvidia/deepstream_reference_apps/deepstream-ipc-test-sr")

add_test(NAME issue_465_contract_oracle COMMAND "${Python3_EXECUTABLE}"
                                                "${CMAKE_CURRENT_LIST_DIR}/test_contract.py")
add_test(NAME issue_465_manifest
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/verify_manifest.py"
                 "${ISSUE465_ROOT}")
add_test(NAME issue_465_hash_pins COMMAND "${Python3_EXECUTABLE}"
                                          "${CMAKE_CURRENT_LIST_DIR}/test_hash_pins.py")

option(ISSUE_465_ENABLE_AMD "Register Issue 465 AMD device acceptance" OFF)
if(ISSUE_465_ENABLE_AMD)
    if(NOT TARGET gstnvunixfd OR NOT TARGET gst_helper)
        message(FATAL_ERROR "ISSUE_465_ENABLE_AMD requires the mainstream src build")
    endif()
    pkg_check_modules(ISSUE465_GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                      gstreamer-video-1.0)
    pkg_check_modules(ISSUE465_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
    set_source_files_properties(
        "${ISSUE465_APP}/deepstream_ipc_test_app.c"
        "${ISSUE465_APP}/video_template_impl/vt_impl.cpp"
        "${ISSUE465_APP}/video_template_impl/yaml_parser.cpp"
        "${ISSUE465_APP}/latency_serialization/latency_serialization.c"
        PROPERTIES COMPILE_OPTIONS "-w")
    add_executable(issue_465_ipc_app "${ISSUE465_APP}/deepstream_ipc_test_app.c"
                                     "${CMAKE_CURRENT_LIST_DIR}/amd_cuda_runtime_stub.cpp")
    target_include_directories(issue_465_ipc_app BEFORE PRIVATE "${CMAKE_CURRENT_LIST_DIR}"
                                                                "${ISSUE465_ROOT}/includes")
    target_link_libraries(issue_465_ipc_app PRIVATE PkgConfig::ISSUE465_GSTAPP gst_helper
                                                    nvdsgst_meta nvds_meta m)
    set_target_properties(issue_465_ipc_app PROPERTIES OUTPUT_NAME deepstream_ipc_test_app)
    add_dependencies(
        issue_465_ipc_app
        gstnvunixfd
        gstnvurisrcbin
        gstnvinfer
        gstnvvideoconvert
        gstnvmultistream
        gstnvdsvideotemplate
        gstnvmultistreamtiler
        gstnvdsosd
        gstnvv4l2dec)

    add_library(
        issue_465_sr_custom SHARED
        "${ISSUE465_APP}/video_template_impl/vt_impl.cpp"
        "${ISSUE465_APP}/video_template_impl/yaml_parser.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/amd_cuda_runtime_stub.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/custom_link_stub.cpp")
    target_include_directories(
        issue_465_sr_custom BEFORE
        PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${ISSUE465_APP}/video_template_impl"
                "${ISSUE465_ROOT}/includes"
                "${ISSUE465_ROOT}/src/gst-plugins/gst-nvdsvideotemplate/includes")
    target_link_libraries(
        issue_465_sr_custom PRIVATE PkgConfig::ISSUE465_GSTAPP PkgConfig::ISSUE465_YAML gst_helper
                                    nvdsgst_meta nvds_meta)
    target_compile_features(issue_465_sr_custom PRIVATE cxx_std_17)
    target_compile_options(issue_465_sr_custom PRIVATE -include cuda_runtime_api.h)
    set_target_properties(issue_465_sr_custom PROPERTIES PREFIX "" OUTPUT_NAME "libnvds_vt_impl")

    add_library(issue_465_latency MODULE
                "${ISSUE465_APP}/latency_serialization/latency_serialization.c")
    target_link_libraries(issue_465_latency PRIVATE PkgConfig::GST)
    set_target_properties(issue_465_latency PROPERTIES PREFIX "" OUTPUT_NAME
                                                                 "liblatency_serialization")

    add_test(
        NAME issue_465_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --probe
            "$<TARGET_FILE:issue_465_probe>" --manifest "${FIXTURE_ROOT}/manifest.json" --fixture
            "${FIXTURE_ROOT}/ipc_sr_224.mp4" --app "$<TARGET_FILE:issue_465_ipc_app>" --source-dir
            "${ISSUE465_APP}" --unixfd "$<TARGET_FILE:gstnvunixfd>" --plugin-dir
            "${CMAKE_BINARY_DIR}/gst-plugins" --custom-lib "$<TARGET_FILE:issue_465_sr_custom>"
            --latency-lib "$<TARGET_FILE:issue_465_latency>" --sgie-standin
            "${FIXTURE_ROOT}/sgie_standin.onnx" --sr-model
            "${ISSUE465_ROOT}/src/apps/reference_apps/deepstream-ipc-test-sr/super_resolution.onnx"
            --sr-data
            "${ISSUE465_ROOT}/src/apps/reference_apps/deepstream-ipc-test-sr/super_resolution.onnx.data"
    )
    set_tests_properties(
        issue_465_amd_acceptance
        PROPERTIES TIMEOUT
                   600
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "ISSUE465_AMD_ACCEPTANCE=1")
else()
    add_test(
        NAME issue_465_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --probe
            "$<TARGET_FILE:issue_465_probe>" --manifest "${FIXTURE_ROOT}/manifest.json" --fixture
            "${FIXTURE_ROOT}/ipc_sr_224.mp4")
    set_tests_properties(issue_465_amd_acceptance PROPERTIES SKIP_REGULAR_EXPRESSION
                                                             "^SKIP: set ISSUE465_AMD_ACCEPTANCE=1")
endif()
