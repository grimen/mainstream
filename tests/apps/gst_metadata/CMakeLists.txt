# Unmodified DeepStream gst-metadata sample, exercised with generated H.264 (#436).
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST_METADATA REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(GST_METADATA_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(GST_METADATA_APP
    ${GST_METADATA_REPO_ROOT}/src/apps/sample_apps/deepstream-gst-metadata-test/deepstream_gst_metadata.c)
set(GST_METADATA_CUDA_STUBS
    ${GST_METADATA_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs)
set_source_files_properties(${GST_METADATA_APP} PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_gst_metadata_host ${GST_METADATA_APP}
               ${GST_METADATA_CUDA_STUBS}/cuda_runtime_stub.c)
target_include_directories(deepstream_gst_metadata_host PRIVATE
                           ${GST_METADATA_CUDA_STUBS} ${GST_METADATA_REPO_ROOT}/includes)
target_link_libraries(deepstream_gst_metadata_host PRIVATE nvdsgst_meta nvds_meta
                      PkgConfig::GST_METADATA)
add_dependencies(deepstream_gst_metadata_host gstnvv4l2dec gstnvmultistream
                 gstnvinfer gstnvvideoconvert gstnvdsosd gstnveglglessink)

add_test(NAME deepstream_gst_metadata_host
         COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_gst_metadata_host.sh
                 $<TARGET_FILE:deepstream_gst_metadata_host>
                 $<TARGET_FILE_DIR:gstnvv4l2dec>
                 ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(deepstream_gst_metadata_host PROPERTIES
                     TIMEOUT 90 SKIP_RETURN_CODE 77)
