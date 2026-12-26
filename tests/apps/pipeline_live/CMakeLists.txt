find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(PIPELINE_LIVE_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_pipeline_live test_pipeline_live.c)
target_link_libraries(test_pipeline_live PRIVATE PkgConfig::GST nvdsgst_meta nvds_meta
                      ${CMAKE_DL_LIBS})
target_include_directories(test_pipeline_live PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_pipeline_live PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_pipeline_live PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                           "PIPELINE_LIVE_REPO_ROOT=\"${PIPELINE_LIVE_REPO_ROOT}\"")
add_dependencies(test_pipeline_live gstnvvideoconvert gstnvmultistream gstnvinfer gstnvdsosd
                 gstnvmsgconv gstnvmsgbroker)
add_test(NAME pipeline_live_dummy COMMAND test_pipeline_live dummy)
set_tests_properties(pipeline_live_dummy PROPERTIES TIMEOUT 120 ENVIRONMENT
                     "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
add_test(NAME pipeline_live_resnet COMMAND test_pipeline_live resnet)
set_tests_properties(
    pipeline_live_resnet PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# Pristine upstream deepstream-test4 (IoT) app → EOS + JSON on the file
# broker, linked only to production Mainstream libraries and system plugins.
pkg_check_modules(TEST4_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
set(TEST4_APP_DIR ${PIPELINE_LIVE_REPO_ROOT}/src/apps/sample_apps/deepstream-test4)
set(TEST4_APP_SRCS ${TEST4_APP_DIR}/deepstream_test4_app.c
                   ${TEST4_APP_DIR}/deepstream_test4_yml_parse.cpp)
set_source_files_properties(${TEST4_APP_SRCS} PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_test4_host ${TEST4_APP_SRCS})
target_include_directories(deepstream_test4_host PRIVATE ${TEST4_APP_DIR}
                           ${PIPELINE_LIVE_REPO_ROOT}/includes)
target_link_libraries(deepstream_test4_host PRIVATE ms_cudart nvds_yml_parser nvdsgst_meta nvds_meta
                      nvds_batch_jpegenc PkgConfig::GST PkgConfig::TEST4_YAML)
set_target_properties(deepstream_test4_host PROPERTIES CXX_STANDARD 17)

add_library(test4_fixed_bbox_parser SHARED test4_fixed_bbox_parser.cpp)
target_include_directories(test4_fixed_bbox_parser PRIVATE
                           ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer
                           ${PIPELINE_LIVE_REPO_ROOT}/includes)
target_compile_options(test4_fixed_bbox_parser PRIVATE -Wall -Wextra -Werror
                       -Wno-missing-field-initializers -Wno-non-c-typedef-for-linkage)
set_target_properties(test4_fixed_bbox_parser PROPERTIES CXX_STANDARD 17
                      POSITION_INDEPENDENT_CODE ON)

add_custom_target(deepstream_test4_host_run_deps ALL
                  DEPENDS deepstream_test4_host test4_fixed_bbox_parser gstnvvideoconvert
                          gstnvmultistream gstnvinfer gstnvdsosd gstnvmsgconv gstnvmsgbroker
                          gstnvv4l2dec gstnveglglessink)

set(_test4_host_wrapper ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_test4_host.sh)
add_test(NAME deepstream_test4_host_file_broker
         COMMAND /bin/sh ${_test4_host_wrapper}
                 $<TARGET_FILE:deepstream_test4_host>
                 $<TARGET_FILE_DIR:gstnvvideoconvert>
                 $<TARGET_FILE:test4_fixed_bbox_parser>)
# A HIP build cannot allocate device surfaces on a host without an AMD GPU, so
# the stock app crashes there. Run it with the GPU tests until the runtime handles that host.
set_tests_properties(deepstream_test4_host_file_broker PROPERTIES
    LABELS hardware
    TIMEOUT 120
    SKIP_REGULAR_EXPRESSION "^SKIP")
