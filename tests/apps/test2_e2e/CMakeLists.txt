# test2 e2e — deepstream-test2 shape with nvinfer + nvtracker (issue #83)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0)
get_filename_component(TEST2_E2E_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_test2_e2e test_test2_e2e.c)
target_link_libraries(test_test2_e2e PRIVATE PkgConfig::GSTAPP nvdsgst_meta nvds_meta
                      gstelements_nvinfer ${CMAKE_DL_LIBS})
target_include_directories(test_test2_e2e PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_test2_e2e PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_test2_e2e PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                           "TEST2_E2E_REPO_ROOT=\"${TEST2_E2E_REPO_ROOT}\""
                           "TEST2_E2E_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
add_dependencies(test_test2_e2e gstnvvideoconvert gstnvmultistream gstnvdsosd gstnvv4l2enc
                 gstnvinfer gstnvtracker)
add_test(NAME test2_e2e_dummy COMMAND test_test2_e2e dummy)
set_tests_properties(test2_e2e_dummy PROPERTIES TIMEOUT 60)
add_test(NAME test2_e2e_yolo COMMAND test_test2_e2e yolo)
set_tests_properties(test2_e2e_yolo PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

# #376: pristine upstream deepstream_test2_app.c (PGIE + nvtracker + 2x SGIE),
# linked only to production Mainstream libraries and system GStreamer plugins.
set(TEST2_APP ${TEST2_E2E_REPO_ROOT}/src/apps/sample_apps/deepstream-test2/deepstream_test2_app.c)
set_source_files_properties(${TEST2_APP} PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_test2_host ${TEST2_APP})
target_include_directories(deepstream_test2_host PRIVATE ${TEST2_E2E_REPO_ROOT}/includes)
target_link_libraries(deepstream_test2_host PRIVATE ms_cudart nvdsgst_meta nvds_meta nvds_yml_parser
                      PkgConfig::GSTAPP)
add_custom_target(deepstream_test2_host_run_deps ALL
                  DEPENDS deepstream_test2_host gstnvvideoconvert gstnvmultistream
                          gstnvdsosd gstnvv4l2dec gstnvinfer gstnvtracker
                          gstnveglglessink)

set(_test2_host_bin $<TARGET_FILE:deepstream_test2_host>)
set(_test2_host_wrapper ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_test2_host.sh)
set(_test2_host_args
    ${_test2_host_bin}
    $<TARGET_FILE_DIR:gstnvvideoconvert>
    ${CMAKE_CURRENT_SOURCE_DIR}/host
    ${TEST2_E2E_REPO_ROOT}/src/apps/sample_apps/deepstream-test2
    ${TEST2_E2E_REPO_ROOT})
foreach(_mode dummy stock yml)
    add_test(NAME deepstream_test2_host_${_mode}
             COMMAND /bin/sh ${_test2_host_wrapper} ${_mode} ${_test2_host_args})
    set_tests_properties(deepstream_test2_host_${_mode} PROPERTIES TIMEOUT 60)
endforeach()
add_test(NAME deepstream_test2_host_yolo
         COMMAND /bin/sh ${_test2_host_wrapper} yolo ${_test2_host_args})
set_tests_properties(deepstream_test2_host_yolo PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")
