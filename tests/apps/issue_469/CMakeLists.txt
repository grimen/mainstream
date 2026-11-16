if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(issue_469_cpu_contract CXX)
    enable_testing()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)

add_library(issue_469_probe SHARED action_probe.cpp)
target_compile_features(issue_469_probe PRIVATE cxx_std_17)
target_compile_options(issue_469_probe PRIVATE -Wall -Wextra -Werror)
target_include_directories(issue_469_probe PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../includes")
target_link_libraries(issue_469_probe PRIVATE PkgConfig::GST dl)
set_target_properties(issue_469_probe PROPERTIES PREFIX "")

get_filename_component(ISSUE469_REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(RUNNER "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py")
set(RESULTS "${CMAKE_CURRENT_BINARY_DIR}/results")
add_test(NAME issue_469_contract_oracle COMMAND "${Python3_EXECUTABLE}"
                                                "${CMAKE_CURRENT_LIST_DIR}/test_contract.py")
add_test(NAME issue_469_manifest
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/verify_manifest.py"
                 "${ISSUE469_REPO}")
add_test(NAME issue_469_hash_pins COMMAND "${Python3_EXECUTABLE}"
                                          "${CMAKE_CURRENT_LIST_DIR}/test_hash_pins.py")
foreach(VARIANT cpp flow pipeline agreement)
    add_test(
        NAME issue_469_${VARIANT}
        COMMAND "${Python3_EXECUTABLE}" "${RUNNER}" --variant "${VARIANT}" --repo
                "${ISSUE469_REPO}" --probe "$<TARGET_FILE:issue_469_probe>" --results "${RESULTS}")
    set_tests_properties(
        issue_469_${VARIANT} PROPERTIES SKIP_REGULAR_EXPRESSION
                                        "^SKIP: set ISSUE469_AMD_ACCEPTANCE=1" RUN_SERIAL TRUE)
endforeach()
set_tests_properties(issue_469_flow PROPERTIES DEPENDS issue_469_cpp)
set_tests_properties(issue_469_pipeline PROPERTIES DEPENDS issue_469_flow)
set_tests_properties(issue_469_agreement PROPERTIES DEPENDS issue_469_pipeline)

find_program(ISSUE469_HIPCC hipcc PATHS /opt/rocm/bin)
if(TARGET nvds_service_maker
   AND TARGET gstnvdspreprocess
   AND TARGET gstnvinfer
   AND TARGET gstnvmultistream
   AND TARGET gstnvvideoconvert
   AND TARGET gstnvdsosd
   AND TARGET gstnveglglessink
   AND TARGET gstnvurisrcbin
   AND TARGET gstnvmultistreamtiler
   AND ISSUE469_HIPCC)
    set(ISSUE469_APP_DIR
        "${ISSUE469_REPO}/src/service-maker/sources/apps/cpp/deepstream_3d_action_recognition_app")
    add_executable(issue_469_cpp_app "${ISSUE469_APP_DIR}/deepstream_3d_action_recognition.cpp")
    target_include_directories(
        issue_469_cpp_app PRIVATE "${ISSUE469_REPO}/src/service-maker/includes"
                                  "${ISSUE469_REPO}/includes")
    target_compile_features(issue_469_cpp_app PRIVATE cxx_std_17)
    target_link_libraries(issue_469_cpp_app PRIVATE nvds_service_maker)
    set_target_properties(
        issue_469_cpp_app PROPERTIES OUTPUT_NAME deepstream-3d-action-recognition-app
                                     BUILD_RPATH "${CMAKE_BINARY_DIR}")

    set(ISSUE469_SEQ_DIR
        "${ISSUE469_REPO}/src/apps/sample_apps/deepstream-3d-action-recognition/custom_sequence_preprocess"
    )
    set(ISSUE469_CUSTOM_SO "${CMAKE_CURRENT_BINARY_DIR}/libnvds_custom_sequence_preprocess.so")
    pkg_check_modules(ISSUE469_GST_MOD REQUIRED gstreamer-1.0 gstreamer-video-1.0)
    add_custom_command(
        OUTPUT "${ISSUE469_CUSTOM_SO}"
        COMMAND
            "${ISSUE469_HIPCC}" --offload-arch=gfx1100 -shared -fPIC -fvisibility=hidden -std=c++14
            -DCUstream_st=ihipStream_t -I
            "${ISSUE469_REPO}/src/libs/gstelements/nvdspreprocess/cuda_shim" -I
            "${ISSUE469_REPO}/includes" -I
            "${ISSUE469_REPO}/src/gst-plugins/gst-nvdspreprocess/include" -I "${ISSUE469_SEQ_DIR}"
            ${ISSUE469_GST_MOD_CFLAGS} "${ISSUE469_SEQ_DIR}/sequence_preprocess_kernel.cu"
            "${ISSUE469_SEQ_DIR}/sequence_image_process.cpp" -L/opt/rocm/lib -lamdhip64 -o
            "${ISSUE469_CUSTOM_SO}"
        DEPENDS "${ISSUE469_SEQ_DIR}/sequence_preprocess_kernel.cu"
                "${ISSUE469_SEQ_DIR}/sequence_preprocess_kernel.h"
                "${ISSUE469_SEQ_DIR}/sequence_image_process.cpp"
                "${ISSUE469_SEQ_DIR}/sequence_image_process.h"
                "${ISSUE469_SEQ_DIR}/seq_process_common.h"
                "${ISSUE469_REPO}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda_runtime.h"
                "${ISSUE469_REPO}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda.h"
        VERBATIM)
    add_custom_target(issue_469_sequence_lib DEPENDS "${ISSUE469_CUSTOM_SO}")
    add_dependencies(
        issue_469_cpp_app
        issue_469_sequence_lib
        gstnvdspreprocess
        gstnvinfer
        gstnvmultistream
        gstnvvideoconvert
        gstnvdsosd
        gstnveglglessink
        gstnvurisrcbin
        gstnvmultistreamtiler)

    set(ISSUE469_FIXTURE_DIR "${ISSUE469_REPO}/tests/fixtures/issue_469")
    # The counted pin is this committed copy. Rebuilding the hipcc output must not move it.
    set(ISSUE469_PINNED_SEQUENCE_LIB
        "${ISSUE469_FIXTURE_DIR}/libnvds_custom_sequence_preprocess.so")
    foreach(VARIANT cpp flow pipeline agreement)
        set_tests_properties(
            issue_469_${VARIANT}
            PROPERTIES
                TIMEOUT
                900
                LABELS
                hardware
                ENVIRONMENT
                "ISSUE469_AMD_ACCEPTANCE=1;ISSUE469_CPP_APP=$<TARGET_FILE:issue_469_cpp_app>;ISSUE469_MODEL_DIR=${ISSUE469_FIXTURE_DIR};ISSUE469_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;ISSUE469_PYTHONPATH=${ISSUE469_REPO}/src/bindings;ISSUE469_OPEN_SEQUENCE_LIB=${ISSUE469_PINNED_SEQUENCE_LIB}"
        )
    endforeach()
endif()
