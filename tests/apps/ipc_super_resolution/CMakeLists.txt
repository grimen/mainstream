if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(ipc_super_resolution_cpu_contract C)
    enable_testing()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-allocators-1.0)

add_library(ipc_super_resolution_probe SHARED ipc_sr_probe.c)
target_link_libraries(ipc_super_resolution_probe PRIVATE PkgConfig::GST dl)
target_compile_options(ipc_super_resolution_probe PRIVATE -Wall -Wextra -Werror)
set_target_properties(ipc_super_resolution_probe PROPERTIES PREFIX "")

set(FIXTURE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../fixtures/ipc_super_resolution")
get_filename_component(IPC_SUPER_RESOLUTION_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(IPC_SUPER_RESOLUTION_APP
    "${IPC_SUPER_RESOLUTION_ROOT}/examples/nvidia/deepstream_reference_apps/deepstream-ipc-test-sr")

add_test(NAME ipc_super_resolution_contract_oracle COMMAND "${Python3_EXECUTABLE}"
                                                "${CMAKE_CURRENT_LIST_DIR}/test_contract.py")
add_test(NAME ipc_super_resolution_manifest
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/verify_manifest.py"
                 "${IPC_SUPER_RESOLUTION_ROOT}")
add_test(NAME ipc_super_resolution_hash_pins COMMAND "${Python3_EXECUTABLE}"
                                          "${CMAKE_CURRENT_LIST_DIR}/test_hash_pins.py")

option(IPC_SUPER_RESOLUTION_ENABLE_AMD "Register AMD device acceptance" OFF)
if(IPC_SUPER_RESOLUTION_ENABLE_AMD)
    if(NOT TARGET gstnvunixfd OR NOT TARGET gst_helper)
        message(FATAL_ERROR "IPC_SUPER_RESOLUTION_ENABLE_AMD requires the mainstream src build")
    endif()
    pkg_check_modules(IPC_SUPER_RESOLUTION_GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                      gstreamer-video-1.0)
    pkg_check_modules(IPC_SUPER_RESOLUTION_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
    set_source_files_properties(
        "${IPC_SUPER_RESOLUTION_APP}/deepstream_ipc_test_app.c"
        "${IPC_SUPER_RESOLUTION_APP}/video_template_impl/vt_impl.cpp"
        "${IPC_SUPER_RESOLUTION_APP}/video_template_impl/yaml_parser.cpp"
        "${IPC_SUPER_RESOLUTION_APP}/latency_serialization/latency_serialization.c"
        PROPERTIES COMPILE_OPTIONS "-w")
    add_executable(ipc_super_resolution_ipc_app "${IPC_SUPER_RESOLUTION_APP}/deepstream_ipc_test_app.c"
                                     "${CMAKE_CURRENT_LIST_DIR}/amd_cuda_runtime_stub.cpp")
    target_include_directories(ipc_super_resolution_ipc_app BEFORE PRIVATE "${CMAKE_CURRENT_LIST_DIR}"
                                                                "${IPC_SUPER_RESOLUTION_ROOT}/includes")
    target_link_libraries(ipc_super_resolution_ipc_app PRIVATE PkgConfig::IPC_SUPER_RESOLUTION_GSTAPP gst_helper
                                                    nvdsgst_meta nvds_meta m)
    set_target_properties(ipc_super_resolution_ipc_app PROPERTIES OUTPUT_NAME deepstream_ipc_test_app)
    add_dependencies(
        ipc_super_resolution_ipc_app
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
        ipc_super_resolution_sr_custom SHARED
        "${IPC_SUPER_RESOLUTION_APP}/video_template_impl/vt_impl.cpp"
        "${IPC_SUPER_RESOLUTION_APP}/video_template_impl/yaml_parser.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/amd_cuda_runtime_stub.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/custom_link_stub.cpp")
    target_include_directories(
        ipc_super_resolution_sr_custom BEFORE
        PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${IPC_SUPER_RESOLUTION_APP}/video_template_impl"
                "${IPC_SUPER_RESOLUTION_ROOT}/includes"
                "${IPC_SUPER_RESOLUTION_ROOT}/src/gst-plugins/gst-nvdsvideotemplate/includes")
    target_link_libraries(
        ipc_super_resolution_sr_custom PRIVATE PkgConfig::IPC_SUPER_RESOLUTION_GSTAPP PkgConfig::IPC_SUPER_RESOLUTION_YAML gst_helper
                                    nvdsgst_meta nvds_meta)
    target_compile_features(ipc_super_resolution_sr_custom PRIVATE cxx_std_17)
    target_compile_options(ipc_super_resolution_sr_custom PRIVATE -include cuda_runtime_api.h)
    set_target_properties(ipc_super_resolution_sr_custom PROPERTIES PREFIX "" OUTPUT_NAME "libnvds_vt_impl")
    # The acceptance manifest pins the app, this library and gstnvunixfd.
    # Their Debug line tables include sources from the linked static archives.
    mainstream_reproducible_artifact(
        ipc_super_resolution_ipc_app ipc_super_resolution_sr_custom
        gst_helper nvdsgst_meta nvbuf_fdmap nvbufsurface)

    add_library(ipc_super_resolution_latency MODULE
                "${IPC_SUPER_RESOLUTION_APP}/latency_serialization/latency_serialization.c")
    target_link_libraries(ipc_super_resolution_latency PRIVATE PkgConfig::GST)
    set_target_properties(ipc_super_resolution_latency PROPERTIES PREFIX "" OUTPUT_NAME
                                                                 "liblatency_serialization")

    add_test(
        NAME ipc_super_resolution_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --probe
            "$<TARGET_FILE:ipc_super_resolution_probe>" --manifest "${FIXTURE_ROOT}/manifest.json" --fixture
            "${FIXTURE_ROOT}/ipc_sr_224.mp4" --app "$<TARGET_FILE:ipc_super_resolution_ipc_app>" --source-dir
            "${IPC_SUPER_RESOLUTION_APP}" --unixfd "$<TARGET_FILE:gstnvunixfd>" --plugin-dir
            "${CMAKE_BINARY_DIR}/gst-plugins" --custom-lib "$<TARGET_FILE:ipc_super_resolution_sr_custom>"
            --latency-lib "$<TARGET_FILE:ipc_super_resolution_latency>" --sgie-standin
            "${FIXTURE_ROOT}/sgie_standin.onnx" --sr-model
            "${IPC_SUPER_RESOLUTION_ROOT}/src/apps/reference_apps/deepstream-ipc-test-sr/super_resolution.onnx"
            --sr-data
            "${IPC_SUPER_RESOLUTION_ROOT}/src/apps/reference_apps/deepstream-ipc-test-sr/super_resolution.onnx.data"
    )
    set_tests_properties(
        ipc_super_resolution_amd_acceptance
        PROPERTIES TIMEOUT
                   600
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "IPC_SUPER_RESOLUTION_AMD_ACCEPTANCE=1")
else()
    add_test(
        NAME ipc_super_resolution_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --probe
            "$<TARGET_FILE:ipc_super_resolution_probe>" --manifest "${FIXTURE_ROOT}/manifest.json" --fixture
            "${FIXTURE_ROOT}/ipc_sr_224.mp4")
    set_tests_properties(ipc_super_resolution_amd_acceptance PROPERTIES SKIP_REGULAR_EXPRESSION
                                                             "^SKIP: set IPC_SUPER_RESOLUTION_AMD_ACCEPTANCE=1")
endif()
