# #432: build the sample source directly against mainstream's host libraries.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
get_filename_component(APPSRC_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(APPSRC_APP ${APPSRC_REPO_ROOT}/src/apps/sample_apps/deepstream-appsrc-test/deepstream_appsrc_test_app.c)
set(APPSRC_CUDA_STUBS ${APPSRC_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs)
set_source_files_properties(${APPSRC_APP} PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_appsrc_test_host ${APPSRC_APP}
               ${APPSRC_CUDA_STUBS}/cuda_runtime_stub.c)
target_include_directories(deepstream_appsrc_test_host PRIVATE ${APPSRC_CUDA_STUBS}
                           ${APPSRC_REPO_ROOT}/includes)
target_link_libraries(deepstream_appsrc_test_host PRIVATE nvdsgst_meta nvds_meta
                      PkgConfig::GSTAPP)
add_custom_target(deepstream_appsrc_test_host_run_deps ALL
                  DEPENDS deepstream_appsrc_test_host gstnvvideoconvert gstnvmultistream
                          gstnvinfer gstnvdsosd gstnveglglessink)

add_test(NAME deepstream_appsrc_test_host_eos
         COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_appsrc_test_host.sh
                 $<TARGET_FILE:deepstream_appsrc_test_host>
                 $<TARGET_FILE_DIR:gstnvvideoconvert>)
set_tests_properties(deepstream_appsrc_test_host_eos PROPERTIES
                     TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
