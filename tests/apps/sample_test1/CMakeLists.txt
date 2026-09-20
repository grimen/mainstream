# sample-app e2e — deepstream-test1 shape (issue #65)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-base-1.0 gstreamer-video-1.0)
add_executable(test_sample_test1_e2e test_sample_test1_e2e.c)
target_link_libraries(test_sample_test1_e2e PRIVATE PkgConfig::GSTAPP nvdsgst_meta nvds_meta)
target_include_directories(test_sample_test1_e2e PRIVATE
                           ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_sample_test1_e2e PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_sample_test1_e2e PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>")
add_dependencies(test_sample_test1_e2e gstnvvideoconvert gstnvmultistream gstnvdsosd gstnvv4l2enc)
add_test(NAME sample_test1_e2e COMMAND test_sample_test1_e2e)

# #85/#136: unmodified deepstream_test1_host EOS. #141: yolo objects>0 on person clip.
get_filename_component(TEST1_RUN_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_library(gsth264parse_stub MODULE gsth264parse_stub.c)
target_link_libraries(gsth264parse_stub PRIVATE PkgConfig::GSTAPP)
target_compile_options(gsth264parse_stub PRIVATE -Wall -Wextra -Werror)
set_target_properties(gsth264parse_stub PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins-stub)

set(_test1_host_wrapper ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_test1_host.sh)
set(_test1_host_args
    $<TARGET_FILE:deepstream_test1_host>
    $<TARGET_FILE_DIR:gstnvvideoconvert>
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${TEST1_RUN_REPO_ROOT}
    $<TARGET_FILE_DIR:gsth264parse_stub>)
add_custom_target(deepstream_test1_host_run_deps ALL
                  DEPENDS deepstream_test1_host gstnvvideoconvert gstnvmultistream
                          gstnvdsosd gstnvv4l2enc gstnvv4l2dec gstnvinfer
                          gstnveglglessink gsth264parse_stub)

add_test(NAME deepstream_test1_host_eos
         COMMAND /bin/sh ${_test1_host_wrapper} dummy ${_test1_host_args})
set_tests_properties(deepstream_test1_host_eos PROPERTIES TIMEOUT 60)

add_test(NAME deepstream_test1_host_yolo
         COMMAND /bin/sh ${_test1_host_wrapper} yolo ${_test1_host_args})
set_tests_properties(deepstream_test1_host_yolo PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")
