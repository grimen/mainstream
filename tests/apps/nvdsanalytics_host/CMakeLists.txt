# #438: run the NVIDIA analytics sample with tracked CPU-only host patch 0005.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ANALYTICS_HOST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(ANALYTICS_HOST_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(ANALYTICS_HOST_APP_DIR
    ${ANALYTICS_HOST_REPO_ROOT}/src/apps/sample_apps/deepstream-nvdsanalytics-test)
set(ANALYTICS_HOST_APP ${ANALYTICS_HOST_APP_DIR}/deepstream_nvdsanalytics_test.cpp)
set_source_files_properties(${ANALYTICS_HOST_APP} PROPERTIES COMPILE_FLAGS "-w")
add_executable(
    deepstream_nvdsanalytics_host
    ${ANALYTICS_HOST_APP}
    ${ANALYTICS_HOST_REPO_ROOT}/tests/apps/test3_multiuri/gst_nvmessage_standin.c)
target_include_directories(deepstream_nvdsanalytics_host
                           PRIVATE ${ANALYTICS_HOST_APP_DIR} ${ANALYTICS_HOST_REPO_ROOT}/includes)
target_link_libraries(deepstream_nvdsanalytics_host PRIVATE ms_cudart nvdsgst_meta nvds_meta
                                                            PkgConfig::ANALYTICS_HOST_GST m)
target_compile_definitions(deepstream_nvdsanalytics_host PRIVATE MAINSTREAM_HOST_MEMORY=1)
set_target_properties(deepstream_nvdsanalytics_host PROPERTIES CXX_STANDARD 17)

add_library(analytics_host_bbox_parser SHARED analytics_host_bbox_parser.cpp)
target_include_directories(
    analytics_host_bbox_parser PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer
                                       ${ANALYTICS_HOST_REPO_ROOT}/includes)
target_compile_options(
    analytics_host_bbox_parser PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                       -Wno-non-c-typedef-for-linkage)
set_target_properties(analytics_host_bbox_parser PROPERTIES CXX_STANDARD 17)

add_custom_target(
    deepstream_nvdsanalytics_host_run_deps ALL
    DEPENDS deepstream_nvdsanalytics_host
            analytics_host_bbox_parser
            gstnvmultistream
            gstnvinfer
            gstnvtracker
            gstnvdsanalytics
            gstnvmultistreamtiler
            gstnvvideoconvert
            gstnvdsosd
            gstnvv4l2dec
            gstnveglglessink)

add_test(
    NAME deepstream_nvdsanalytics_host
    COMMAND
        /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_nvdsanalytics_host.sh
        $<TARGET_FILE:deepstream_nvdsanalytics_host> $<TARGET_FILE_DIR:gstnvvideoconvert>
        $<TARGET_FILE:analytics_host_bbox_parser> ${ANALYTICS_HOST_APP_DIR})
set_tests_properties(deepstream_nvdsanalytics_host PROPERTIES TIMEOUT 300 SKIP_REGULAR_EXPRESSION
                                                              "(^|\n)SKIP: ")
