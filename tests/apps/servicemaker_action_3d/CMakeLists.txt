if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(servicemaker_action_3d_cpu_contract CXX)
    enable_testing()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)

add_library(servicemaker_action_3d_probe SHARED action_probe.cpp)
target_compile_features(servicemaker_action_3d_probe PRIVATE cxx_std_17)
target_compile_options(servicemaker_action_3d_probe PRIVATE -Wall -Wextra -Werror)
target_include_directories(servicemaker_action_3d_probe PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../includes")
target_link_libraries(servicemaker_action_3d_probe PRIVATE PkgConfig::GST dl)
set_target_properties(servicemaker_action_3d_probe PROPERTIES PREFIX "")

get_filename_component(SERVICEMAKER_ACTION_3D_REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(RUNNER "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py")
set(RESULTS "${CMAKE_CURRENT_BINARY_DIR}/results")
add_test(NAME servicemaker_action_3d_contract_oracle COMMAND "${Python3_EXECUTABLE}"
                                                "${CMAKE_CURRENT_LIST_DIR}/test_contract.py")
add_test(NAME servicemaker_action_3d_manifest
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/verify_manifest.py"
                 "${SERVICEMAKER_ACTION_3D_REPO}")
add_test(NAME servicemaker_action_3d_hash_pins COMMAND "${Python3_EXECUTABLE}"
                                          "${CMAKE_CURRENT_LIST_DIR}/test_hash_pins.py")
foreach(VARIANT cpp flow pipeline agreement)
    add_test(
        NAME servicemaker_action_3d_${VARIANT}
        COMMAND "${Python3_EXECUTABLE}" "${RUNNER}" --variant "${VARIANT}" --repo
                "${SERVICEMAKER_ACTION_3D_REPO}" --probe "$<TARGET_FILE:servicemaker_action_3d_probe>" --results "${RESULTS}")
    set_tests_properties(
        servicemaker_action_3d_${VARIANT} PROPERTIES SKIP_REGULAR_EXPRESSION
                                        "^SKIP: set SERVICEMAKER_ACTION_3D_AMD_ACCEPTANCE=1" SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
endforeach()
set_tests_properties(servicemaker_action_3d_flow PROPERTIES DEPENDS servicemaker_action_3d_cpp)
set_tests_properties(servicemaker_action_3d_pipeline PROPERTIES DEPENDS servicemaker_action_3d_flow)
set_tests_properties(servicemaker_action_3d_agreement PROPERTIES DEPENDS servicemaker_action_3d_pipeline)

find_program(SERVICEMAKER_ACTION_3D_HIPCC hipcc PATHS /opt/rocm/bin)
if(TARGET nvds_service_maker
   AND TARGET gstnvdspreprocess
   AND TARGET gstnvinfer
   AND TARGET gstnvmultistream
   AND TARGET gstnvvideoconvert
   AND TARGET gstnvdsosd
   AND TARGET gstnveglglessink
   AND TARGET gstnvurisrcbin
   AND TARGET gstnvmultistreamtiler
   AND SERVICEMAKER_ACTION_3D_HIPCC)
    set(SERVICEMAKER_ACTION_3D_APP_DIR
        "${SERVICEMAKER_ACTION_3D_REPO}/src/service-maker/sources/apps/cpp/deepstream_3d_action_recognition_app")
    add_executable(servicemaker_action_3d_cpp_app "${SERVICEMAKER_ACTION_3D_APP_DIR}/deepstream_3d_action_recognition.cpp")
    target_include_directories(
        servicemaker_action_3d_cpp_app PRIVATE "${SERVICEMAKER_ACTION_3D_REPO}/src/service-maker/includes"
                                  "${SERVICEMAKER_ACTION_3D_REPO}/includes")
    target_compile_features(servicemaker_action_3d_cpp_app PRIVATE cxx_std_17)
    target_link_libraries(servicemaker_action_3d_cpp_app PRIVATE nvds_service_maker)
    # The manifest pins this binary's SHA-256: keep build paths out of it.
    file(RELATIVE_PATH SERVICEMAKER_ACTION_3D_TO_BUILD_ROOT "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_BINARY_DIR}")
    set_target_properties(
        servicemaker_action_3d_cpp_app PROPERTIES OUTPUT_NAME deepstream-3d-action-recognition-app
                                     BUILD_RPATH "$ORIGIN/${SERVICEMAKER_ACTION_3D_TO_BUILD_ROOT}")
    mainstream_reproducible_artifact(servicemaker_action_3d_cpp_app)

    set(SERVICEMAKER_ACTION_3D_SEQ_DIR
        "${SERVICEMAKER_ACTION_3D_REPO}/src/apps/sample_apps/deepstream-3d-action-recognition/custom_sequence_preprocess"
    )
    set(SERVICEMAKER_ACTION_3D_CUSTOM_SO "${CMAKE_CURRENT_BINARY_DIR}/libnvds_custom_sequence_preprocess.so")
    pkg_check_modules(SERVICEMAKER_ACTION_3D_GST_MOD REQUIRED gstreamer-1.0 gstreamer-video-1.0)
    add_custom_command(
        OUTPUT "${SERVICEMAKER_ACTION_3D_CUSTOM_SO}"
        COMMAND
            "${SERVICEMAKER_ACTION_3D_HIPCC}" --offload-arch=gfx1100 -shared -fPIC -fvisibility=hidden -std=c++14
            -DCUstream_st=ihipStream_t -I
            "${SERVICEMAKER_ACTION_3D_REPO}/src/libs/gstelements/nvdspreprocess/cuda_shim" -I
            "${SERVICEMAKER_ACTION_3D_REPO}/includes" -I
            "${SERVICEMAKER_ACTION_3D_REPO}/src/gst-plugins/gst-nvdspreprocess/include" -I "${SERVICEMAKER_ACTION_3D_SEQ_DIR}"
            ${SERVICEMAKER_ACTION_3D_GST_MOD_CFLAGS} "${SERVICEMAKER_ACTION_3D_SEQ_DIR}/sequence_preprocess_kernel.cu"
            "${SERVICEMAKER_ACTION_3D_SEQ_DIR}/sequence_image_process.cpp" -L/opt/rocm/lib -lamdhip64 -o
            "${SERVICEMAKER_ACTION_3D_CUSTOM_SO}"
        DEPENDS "${SERVICEMAKER_ACTION_3D_SEQ_DIR}/sequence_preprocess_kernel.cu"
                "${SERVICEMAKER_ACTION_3D_SEQ_DIR}/sequence_preprocess_kernel.h"
                "${SERVICEMAKER_ACTION_3D_SEQ_DIR}/sequence_image_process.cpp"
                "${SERVICEMAKER_ACTION_3D_SEQ_DIR}/sequence_image_process.h"
                "${SERVICEMAKER_ACTION_3D_SEQ_DIR}/seq_process_common.h"
                "${SERVICEMAKER_ACTION_3D_REPO}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda_runtime.h"
                "${SERVICEMAKER_ACTION_3D_REPO}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda.h"
        VERBATIM)
    add_custom_target(servicemaker_action_3d_sequence_lib DEPENDS "${SERVICEMAKER_ACTION_3D_CUSTOM_SO}")
    add_dependencies(
        servicemaker_action_3d_cpp_app
        servicemaker_action_3d_sequence_lib
        gstnvdspreprocess
        gstnvinfer
        gstnvmultistream
        gstnvvideoconvert
        gstnvdsosd
        gstnveglglessink
        gstnvurisrcbin
        gstnvmultistreamtiler)

    set(SERVICEMAKER_ACTION_3D_FIXTURE_DIR "${SERVICEMAKER_ACTION_3D_REPO}/tests/fixtures/servicemaker_action_3d")
    # The counted pin is this committed copy. Rebuilding the hipcc output must not move it.
    set(SERVICEMAKER_ACTION_3D_PINNED_SEQUENCE_LIB
        "${SERVICEMAKER_ACTION_3D_FIXTURE_DIR}/libnvds_custom_sequence_preprocess.so")
    # A --coverage build cannot reproduce the pinned app binary. This switch
    # waives that one pin, and run_acceptance.py honours it only for an app
    # that carries gcov instrumentation; every other pin is still compared.
    set(SERVICEMAKER_ACTION_3D_INSTRUMENTED "")
    if(CMAKE_CXX_FLAGS MATCHES "--coverage")
        set(SERVICEMAKER_ACTION_3D_INSTRUMENTED ";SERVICEMAKER_ACTION_3D_INSTRUMENTED_APP=1")
    endif()
    foreach(VARIANT cpp flow pipeline agreement)
        set_tests_properties(
            servicemaker_action_3d_${VARIANT}
            PROPERTIES
                TIMEOUT
                900
                LABELS
                hardware
                ENVIRONMENT
                "SERVICEMAKER_ACTION_3D_AMD_ACCEPTANCE=1;SERVICEMAKER_ACTION_3D_CPP_APP=$<TARGET_FILE:servicemaker_action_3d_cpp_app>;SERVICEMAKER_ACTION_3D_MODEL_DIR=${SERVICEMAKER_ACTION_3D_FIXTURE_DIR};SERVICEMAKER_ACTION_3D_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;SERVICEMAKER_ACTION_3D_PYTHONPATH=${SERVICEMAKER_ACTION_3D_REPO}/src/bindings;SERVICEMAKER_ACTION_3D_OPEN_SEQUENCE_LIB=${SERVICEMAKER_ACTION_3D_PINNED_SEQUENCE_LIB}${SERVICEMAKER_ACTION_3D_INSTRUMENTED}"
        )
    endforeach()
endif()

# CPU contract run of the unchanged app: GStreamer stand-ins supply the
# preprocess/classifier metadata it reads, so no HIP or nvinfer is needed.
if(TARGET nvds_service_maker AND TARGET nvds_meta AND TARGET nvdsgst_meta)
    add_executable(servicemaker_action_3d_cpu_app
                   "${SERVICEMAKER_ACTION_3D_REPO}/src/service-maker/sources/apps/cpp/deepstream_3d_action_recognition_app/deepstream_3d_action_recognition.cpp")
    target_include_directories(servicemaker_action_3d_cpu_app PRIVATE "${SERVICEMAKER_ACTION_3D_REPO}/src/service-maker/includes"
                                                                      "${SERVICEMAKER_ACTION_3D_REPO}/includes")
    target_compile_features(servicemaker_action_3d_cpu_app PRIVATE cxx_std_17)
    target_link_libraries(servicemaker_action_3d_cpu_app PRIVATE nvds_service_maker)

    pkg_check_modules(SERVICEMAKER_ACTION_3D_GST_BASE REQUIRED IMPORTED_TARGET gstreamer-base-1.0)
    add_library(servicemaker_action_3d_standin MODULE action_meta_standin.cpp)
    target_compile_features(servicemaker_action_3d_standin PRIVATE cxx_std_17)
    target_include_directories(servicemaker_action_3d_standin PRIVATE "${SERVICEMAKER_ACTION_3D_REPO}/includes")
    target_link_libraries(servicemaker_action_3d_standin PRIVATE PkgConfig::SERVICEMAKER_ACTION_3D_GST_BASE
                                                                 nvdsgst_meta nvds_meta)
    set_target_properties(servicemaker_action_3d_standin PROPERTIES OUTPUT_NAME smactionstandin)
    mainstream_gst_test_stub(servicemaker_action_3d_standin servicemaker-action-3d)

    add_library(servicemaker_action_3d_display_fail SHARED action_display_fail_shim.cpp)
    target_include_directories(servicemaker_action_3d_display_fail PRIVATE "${SERVICEMAKER_ACTION_3D_REPO}/includes")
    target_link_libraries(servicemaker_action_3d_display_fail PRIVATE PkgConfig::GST dl)
    add_dependencies(servicemaker_action_3d_cpu_app servicemaker_action_3d_standin servicemaker_action_3d_display_fail)

    add_test(NAME servicemaker_action_3d_cpu_app
             COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_cpu_app.py" --app
                     "$<TARGET_FILE:servicemaker_action_3d_cpu_app>" --plugin-dir
                     "$<TARGET_FILE_DIR:servicemaker_action_3d_standin>" --shim
                     "$<TARGET_FILE:servicemaker_action_3d_display_fail>")
    set_tests_properties(servicemaker_action_3d_cpu_app PROPERTIES TIMEOUT 300)
endif()
