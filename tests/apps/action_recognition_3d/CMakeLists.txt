# CPU compile boundary plus the AMD action-recognition acceptance.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ACTION_RECOGNITION_3D_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
get_filename_component(ACTION_RECOGNITION_3D_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ACTION_RECOGNITION_3D_APP_DIR "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/apps/sample_apps/deepstream-3d-action-recognition")
add_library(
    action_recognition_3d_unmodified_sample_compile OBJECT
    "${ACTION_RECOGNITION_3D_APP_DIR}/deepstream_3d_action_recognition.cpp"
    "${ACTION_RECOGNITION_3D_APP_DIR}/deepstream_action_config_parse.cpp")
target_compile_features(action_recognition_3d_unmodified_sample_compile PRIVATE cxx_std_14)
target_include_directories(
    action_recognition_3d_unmodified_sample_compile
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${ACTION_RECOGNITION_3D_REPO_ROOT}/includes"
            "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/gst-plugins/gst-nvdspreprocess/include")
target_link_libraries(action_recognition_3d_unmodified_sample_compile PRIVATE PkgConfig::ACTION_RECOGNITION_3D_GST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME action_recognition_3d_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                         "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME action_recognition_3d_fixture COMMAND "${Python3_EXECUTABLE}"
                                        "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")

option(ACTION_RECOGNITION_3D_ENABLE_AMD "Register AMD action-recognition acceptance" OFF)
if(ACTION_RECOGNITION_3D_ENABLE_AMD)
    if(NOT TARGET gstnvinfer
       OR NOT TARGET gstnvdspreprocess
       OR NOT TARGET gstnvmultistream
       OR NOT TARGET gstnvvideoconvert
       OR NOT TARGET gst_helper
       OR NOT TARGET nvdsgst_meta)
        message(FATAL_ERROR "ACTION_RECOGNITION_3D_ENABLE_AMD requires the mainstream src build")
    endif()
    add_executable(action_recognition_3d_action_app "${ACTION_RECOGNITION_3D_APP_DIR}/deepstream_3d_action_recognition.cpp"
                                        "${ACTION_RECOGNITION_3D_APP_DIR}/deepstream_action_config_parse.cpp")
    target_include_directories(
        action_recognition_3d_action_app BEFORE
        PRIVATE "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/libs/ms_cudart/include" "${ACTION_RECOGNITION_3D_REPO_ROOT}/includes"
                "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/gst-plugins/gst-nvdspreprocess/include")
    target_compile_features(action_recognition_3d_action_app PRIVATE cxx_std_14)
    target_compile_options(action_recognition_3d_action_app PRIVATE -w)
    target_link_libraries(
        action_recognition_3d_action_app
        PRIVATE PkgConfig::ACTION_RECOGNITION_3D_GST
                nvdsgst_meta
                nvds_meta
                gst_helper
                ms_cudart
                m
                dl)
    set_target_properties(action_recognition_3d_action_app PROPERTIES OUTPUT_NAME
                                                          deepstream-3d-action-recognition)
    add_dependencies(action_recognition_3d_action_app gstnvdspreprocess gstnvinfer gstnvmultistream
                     gstnvvideoconvert)

    set(ACTION_RECOGNITION_3D_SEQ_DIR "${ACTION_RECOGNITION_3D_APP_DIR}/custom_sequence_preprocess")
    set(ACTION_RECOGNITION_3D_CUSTOM_SO "${CMAKE_CURRENT_BINARY_DIR}/libnvds_custom_sequence_preprocess.so")
    find_program(ACTION_RECOGNITION_3D_HIPCC hipcc PATHS /opt/rocm/bin REQUIRED)
    pkg_check_modules(ACTION_RECOGNITION_3D_GST_MOD REQUIRED gstreamer-1.0 gstreamer-video-1.0)
    add_custom_command(
        OUTPUT "${ACTION_RECOGNITION_3D_CUSTOM_SO}"
        COMMAND
            "${ACTION_RECOGNITION_3D_HIPCC}" --offload-arch=gfx1100 -shared -fPIC -fvisibility=hidden -std=c++14
            -DCUstream_st=ihipStream_t -I /opt/rocm/include -I
            "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/libs/gstelements/nvdspreprocess/cuda_shim" -I
            "${ACTION_RECOGNITION_3D_REPO_ROOT}/includes" -I
            "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/gst-plugins/gst-nvdspreprocess/include" -I
            "${ACTION_RECOGNITION_3D_SEQ_DIR}" ${ACTION_RECOGNITION_3D_GST_MOD_CFLAGS}
            "${ACTION_RECOGNITION_3D_SEQ_DIR}/sequence_preprocess_kernel.cu"
            "${ACTION_RECOGNITION_3D_SEQ_DIR}/sequence_image_process.cpp" -L/opt/rocm/lib -lamdhip64 -o
            "${ACTION_RECOGNITION_3D_CUSTOM_SO}"
        DEPENDS "${ACTION_RECOGNITION_3D_SEQ_DIR}/sequence_preprocess_kernel.cu"
                "${ACTION_RECOGNITION_3D_SEQ_DIR}/sequence_preprocess_kernel.h"
                "${ACTION_RECOGNITION_3D_SEQ_DIR}/sequence_image_process.cpp"
                "${ACTION_RECOGNITION_3D_SEQ_DIR}/sequence_image_process.h"
                "${ACTION_RECOGNITION_3D_SEQ_DIR}/seq_process_common.h"
                "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda_runtime.h"
                "${ACTION_RECOGNITION_3D_REPO_ROOT}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda.h"
        VERBATIM)
    add_custom_target(action_recognition_3d_sequence_lib DEPENDS "${ACTION_RECOGNITION_3D_CUSTOM_SO}")
    add_dependencies(action_recognition_3d_action_app action_recognition_3d_sequence_lib)

    add_library(action_recognition_3d_meta_probe SHARED "${CMAKE_CURRENT_SOURCE_DIR}/meta_probe.cpp")
    target_include_directories(action_recognition_3d_meta_probe PRIVATE "${ACTION_RECOGNITION_3D_REPO_ROOT}/includes")
    target_link_libraries(action_recognition_3d_meta_probe PRIVATE PkgConfig::ACTION_RECOGNITION_3D_GST nvdsgst_meta
                                                       nvds_meta dl)
    target_compile_features(action_recognition_3d_meta_probe PRIVATE cxx_std_17)
    target_compile_options(action_recognition_3d_meta_probe PRIVATE -Wall -Wextra -Werror)
    set_target_properties(action_recognition_3d_meta_probe PROPERTIES PREFIX "")

    add_test(NAME action_recognition_3d_amd_acceptance
             COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
                     "$<TARGET_FILE:action_recognition_3d_action_app>")
    set_tests_properties(
        action_recognition_3d_amd_acceptance
        PROPERTIES
            TIMEOUT
            600
            RUN_SERIAL
            TRUE
            LABELS
            hardware
            ENVIRONMENT
            "ACTION_RECOGNITION_3D_ENABLE_AMD=1;ACTION_RECOGNITION_3D_META_PROBE=$<TARGET_FILE:action_recognition_3d_meta_probe>;ACTION_RECOGNITION_3D_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;ACTION_RECOGNITION_3D_CUSTOM_LIB=${ACTION_RECOGNITION_3D_CUSTOM_SO}"
    )
else()
    add_test(NAME action_recognition_3d_amd_acceptance COMMAND "${Python3_EXECUTABLE}"
                                                   "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
    set_tests_properties(
        action_recognition_3d_amd_acceptance
        PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP: AMD action-recognition acceptance" TIMEOUT
                   120)
endif()
