find_package(PkgConfig REQUIRED)
pkg_check_modules(RT_SOURCE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
get_filename_component(RT_SOURCE_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(RT_SOURCE_APP ${RT_SOURCE_REPO_ROOT}/src/apps/reference_apps/runtime_source_add_delete/deepstream_test_rt_src_add_del.c)
set(RT_SOURCE_CUDA_STUBS ${RT_SOURCE_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs)
set(RT_SOURCE_NVMSG ${RT_SOURCE_REPO_ROOT}/tests/apps/test3_multiuri/gst_nvmessage_standin.c)
set_source_files_properties(${RT_SOURCE_APP} PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_rt_source_host ${RT_SOURCE_APP}
               ${RT_SOURCE_CUDA_STUBS}/cuda_runtime_stub.c ${RT_SOURCE_NVMSG})
target_include_directories(deepstream_rt_source_host PRIVATE
                           ${RT_SOURCE_CUDA_STUBS} ${RT_SOURCE_REPO_ROOT}/includes)
target_link_libraries(deepstream_rt_source_host PRIVATE nvdsgst_meta nvds_meta
                      PkgConfig::RT_SOURCE_GST m)

# The portable runtime lacks nvvideoencfilesinkbin. The test-only stand-in
# forwards buffers to fakesink while preserving the sample's GObject surface.
add_library(gstrtsourcesinkstandin MODULE sink_standin.c)
target_link_libraries(gstrtsourcesinkstandin PRIVATE PkgConfig::RT_SOURCE_GST)
target_compile_options(gstrtsourcesinkstandin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstrtsourcesinkstandin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins-rt-source-standin)
add_dependencies(deepstream_rt_source_host gstrtsourcesinkstandin gstnvvideoconvert gstnvmultistream
                 gstnvinfer gstnvtracker gstnvmultistreamtiler gstnvdsosd
                 gstnvv4l2dec)
add_test(NAME deepstream_rt_source_host
         COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_rt_source_host.sh
                 $<TARGET_FILE:deepstream_rt_source_host>
                 $<TARGET_FILE_DIR:gstnvvideoconvert>
                 $<TARGET_FILE_DIR:gstrtsourcesinkstandin>
                 ${RT_SOURCE_REPO_ROOT}/tests/apps/test2_e2e/host
                 ${RT_SOURCE_REPO_ROOT}/src/apps/reference_apps/runtime_source_add_delete
                 ${RT_SOURCE_CUDA_STUBS}
                 ${RT_SOURCE_NVMSG}
                 ${RT_SOURCE_REPO_ROOT}/includes
                 $<TARGET_FILE:nvdsgst_meta>
                 $<TARGET_FILE:nvds_meta>)
set_tests_properties(deepstream_rt_source_host PROPERTIES
    TIMEOUT 145 SKIP_REGULAR_EXPRESSION "(^|\n)SKIP: ")
