# #457 CPU compile boundary plus the AMD action-recognition acceptance.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE457_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
get_filename_component(ISSUE457_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE457_APP_DIR "${ISSUE457_REPO_ROOT}/src/apps/sample_apps/deepstream-3d-action-recognition")
add_library(
    issue_457_unmodified_sample_compile OBJECT
    "${ISSUE457_APP_DIR}/deepstream_3d_action_recognition.cpp"
    "${ISSUE457_APP_DIR}/deepstream_action_config_parse.cpp")
target_compile_features(issue_457_unmodified_sample_compile PRIVATE cxx_std_14)
target_include_directories(
    issue_457_unmodified_sample_compile
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${ISSUE457_REPO_ROOT}/includes"
            "${ISSUE457_REPO_ROOT}/src/gst-plugins/gst-nvdspreprocess/include")
target_link_libraries(issue_457_unmodified_sample_compile PRIVATE PkgConfig::ISSUE457_GST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_457_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                         "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME issue_457_fixture COMMAND "${Python3_EXECUTABLE}"
                                        "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")

option(ISSUE_457_ENABLE_AMD "Register Issue 457 AMD action-recognition acceptance" OFF)
if(ISSUE_457_ENABLE_AMD)
    if(NOT TARGET gstnvinfer
       OR NOT TARGET gstnvdspreprocess
       OR NOT TARGET gstnvmultistream
       OR NOT TARGET gstnvvideoconvert
       OR NOT TARGET gst_helper
       OR NOT TARGET nvdsgst_meta)
        message(FATAL_ERROR "ISSUE_457_ENABLE_AMD requires the mainstream src build")
    endif()
    add_executable(issue_457_action_app "${ISSUE457_APP_DIR}/deepstream_3d_action_recognition.cpp"
                                        "${ISSUE457_APP_DIR}/deepstream_action_config_parse.cpp")
    target_include_directories(
        issue_457_action_app BEFORE
        PRIVATE "${ISSUE457_REPO_ROOT}/src/libs/ms_cudart/include" "${ISSUE457_REPO_ROOT}/includes"
                "${ISSUE457_REPO_ROOT}/src/gst-plugins/gst-nvdspreprocess/include")
    target_compile_features(issue_457_action_app PRIVATE cxx_std_14)
    target_compile_options(issue_457_action_app PRIVATE -w)
    target_link_libraries(
        issue_457_action_app
        PRIVATE PkgConfig::ISSUE457_GST
                nvdsgst_meta
                nvds_meta
                gst_helper
                ms_cudart
                m
                dl)
    set_target_properties(issue_457_action_app PROPERTIES OUTPUT_NAME
                                                          deepstream-3d-action-recognition)
    add_dependencies(issue_457_action_app gstnvdspreprocess gstnvinfer gstnvmultistream
                     gstnvvideoconvert)

    set(ISSUE457_SEQ_DIR "${ISSUE457_APP_DIR}/custom_sequence_preprocess")
    set(ISSUE457_CUSTOM_SO "${CMAKE_CURRENT_BINARY_DIR}/libnvds_custom_sequence_preprocess.so")
    find_program(ISSUE457_HIPCC hipcc PATHS /opt/rocm/bin REQUIRED)
    pkg_check_modules(ISSUE457_GST_MOD REQUIRED gstreamer-1.0 gstreamer-video-1.0)
    add_custom_command(
        OUTPUT "${ISSUE457_CUSTOM_SO}"
        COMMAND
            "${ISSUE457_HIPCC}" --offload-arch=gfx1100 -shared -fPIC -fvisibility=hidden -std=c++14
            -DCUstream_st=ihipStream_t -I /opt/rocm/include -I
            "${ISSUE457_REPO_ROOT}/src/libs/gstelements/nvdspreprocess/cuda_shim" -I
            "${ISSUE457_REPO_ROOT}/includes" -I
            "${ISSUE457_REPO_ROOT}/src/gst-plugins/gst-nvdspreprocess/include" -I
            "${ISSUE457_SEQ_DIR}" ${ISSUE457_GST_MOD_CFLAGS}
            "${ISSUE457_SEQ_DIR}/sequence_preprocess_kernel.cu"
            "${ISSUE457_SEQ_DIR}/sequence_image_process.cpp" -L/opt/rocm/lib -lamdhip64 -o
            "${ISSUE457_CUSTOM_SO}"
        DEPENDS "${ISSUE457_SEQ_DIR}/sequence_preprocess_kernel.cu"
                "${ISSUE457_SEQ_DIR}/sequence_preprocess_kernel.h"
                "${ISSUE457_SEQ_DIR}/sequence_image_process.cpp"
                "${ISSUE457_SEQ_DIR}/sequence_image_process.h"
                "${ISSUE457_SEQ_DIR}/seq_process_common.h"
                "${ISSUE457_REPO_ROOT}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda_runtime.h"
                "${ISSUE457_REPO_ROOT}/src/libs/gstelements/nvdspreprocess/cuda_shim/cuda.h"
        VERBATIM)
    add_custom_target(issue_457_sequence_lib DEPENDS "${ISSUE457_CUSTOM_SO}")
    add_dependencies(issue_457_action_app issue_457_sequence_lib)

    add_library(issue_457_meta_probe SHARED "${CMAKE_CURRENT_SOURCE_DIR}/meta_probe.cpp")
    target_include_directories(issue_457_meta_probe PRIVATE "${ISSUE457_REPO_ROOT}/includes")
    target_link_libraries(issue_457_meta_probe PRIVATE PkgConfig::ISSUE457_GST nvdsgst_meta
                                                       nvds_meta dl)
    target_compile_features(issue_457_meta_probe PRIVATE cxx_std_17)
    target_compile_options(issue_457_meta_probe PRIVATE -Wall -Wextra -Werror)
    set_target_properties(issue_457_meta_probe PROPERTIES PREFIX "")

    add_test(NAME issue_457_amd_acceptance
             COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
                     "$<TARGET_FILE:issue_457_action_app>")
    set_tests_properties(
        issue_457_amd_acceptance
        PROPERTIES
            TIMEOUT
            600
            RUN_SERIAL
            TRUE
            LABELS
            hardware
            ENVIRONMENT
            "ISSUE457_ENABLE_AMD=1;ISSUE457_META_PROBE=$<TARGET_FILE:issue_457_meta_probe>;ISSUE457_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;ISSUE457_CUSTOM_LIB=${ISSUE457_CUSTOM_SO}"
    )
else()
    add_test(NAME issue_457_amd_acceptance COMMAND "${Python3_EXECUTABLE}"
                                                   "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
    set_tests_properties(
        issue_457_amd_acceptance
        PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP: #457 AMD action-recognition acceptance" TIMEOUT
                   120)
endif()
