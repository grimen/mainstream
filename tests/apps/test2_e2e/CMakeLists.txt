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

# #376: unmodified upstream deepstream_test2_app.c (PGIE + nvtracker + 2x SGIE)
# driven to EOS on this runtime, the way sample_test1 drives test1.
# Upstream source compiled as-is (-w: its warnings are NVIDIA's, not ours).
# CUDA runtime: the CPU stand-in the test1 host already uses (cudaGetDevice /
# cudaGetDeviceProperties, integrated=0 → nveglglessink branch). YAML entry
# point: the real nvds_yml_parser (test2 also calls nvds_parse_tracker).
set(TEST2_APP ${TEST2_E2E_REPO_ROOT}/src/apps/sample_apps/deepstream-test2/deepstream_test2_app.c)
set(TEST2_CUDA_STUBS ${TEST2_E2E_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs)
set_source_files_properties(${TEST2_APP} PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_test2_host ${TEST2_APP} ${TEST2_CUDA_STUBS}/cuda_runtime_stub.c)
target_include_directories(deepstream_test2_host PRIVATE ${TEST2_CUDA_STUBS}
                           ${TEST2_E2E_REPO_ROOT}/includes)
target_link_libraries(deepstream_test2_host PRIVATE nvdsgst_meta nvds_meta nvds_yml_parser
                      PkgConfig::GSTAPP)
# Bare cpu-ci has no gst-plugins-bad: h264parse stand-in that announces caps
# (nvv4l2decoder picks its backend on the caps event). Kept in its own dir;
# the wrapper adds it to GST_PLUGIN_PATH only when h264parse is missing.
add_library(gsttest2h264parsestandin MODULE h264parse_standin.c)
target_link_libraries(gsttest2h264parsestandin PRIVATE PkgConfig::GSTAPP)
target_compile_options(gsttest2h264parsestandin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gsttest2h264parsestandin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins-test2-standin)
add_custom_target(deepstream_test2_host_run_deps ALL
                  DEPENDS deepstream_test2_host gstnvvideoconvert gstnvmultistream
                          gstnvdsosd gstnvv4l2dec gstnvinfer gstnvtracker
                          gstnveglglessink gsttest2h264parsestandin)

set(_test2_host_bin $<TARGET_FILE:deepstream_test2_host>)
set(_test2_host_wrapper ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_test2_host.sh)
set(_test2_host_args
    ${_test2_host_bin}
    $<TARGET_FILE_DIR:gstnvvideoconvert>
    ${CMAKE_CURRENT_SOURCE_DIR}/host
    ${TEST2_E2E_REPO_ROOT}/src/apps/sample_apps/deepstream-test2
    ${TEST2_E2E_REPO_ROOT}
    ${CMAKE_BINARY_DIR}/gst-plugins-test2-standin)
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
