# #437: unmodified upstream user-metadata app, observed at the link boundary.
find_package(PkgConfig REQUIRED)
pkg_check_modules(USER_METADATA_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(USER_METADATA_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(USER_METADATA_APP
    ${USER_METADATA_REPO_ROOT}/src/apps/sample_apps/deepstream-user-metadata-test/deepstream_user_metadata_app.c)
set(USER_METADATA_CUDA_STUBS
    ${USER_METADATA_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs)
set_source_files_properties(${USER_METADATA_APP} PROPERTIES COMPILE_FLAGS "-w")

add_executable(deepstream_user_metadata_host
               ${USER_METADATA_APP}
               ${USER_METADATA_CUDA_STUBS}/cuda_runtime_stub.c
               release_audit.c)
target_include_directories(deepstream_user_metadata_host PRIVATE
                           ${USER_METADATA_CUDA_STUBS}
                           ${USER_METADATA_REPO_ROOT}/includes)
target_link_libraries(deepstream_user_metadata_host PRIVATE
                      nvdsgst_meta nvds_meta PkgConfig::USER_METADATA_GST)
target_compile_options(deepstream_user_metadata_host PRIVATE -Wall -Wextra)
target_link_options(deepstream_user_metadata_host PRIVATE
                    "LINKER:--wrap=nvds_add_user_meta_to_frame")

add_custom_target(deepstream_user_metadata_host_run_deps ALL
                  DEPENDS deepstream_user_metadata_host gstnvvideoconvert
                          gstnvmultistream gstnvinfer gstnvdsosd gstnvv4l2dec
                          gstnveglglessink gsth264parse_stub)

add_test(NAME deepstream_user_metadata_host_eos
         COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_user_metadata_host.sh
                 $<TARGET_FILE:deepstream_user_metadata_host>
                 $<TARGET_FILE_DIR:gstnvvideoconvert>
                 $<TARGET_FILE_DIR:gsth264parse_stub>
                 ${CMAKE_CURRENT_SOURCE_DIR}/check_user_metadata.py)
set_tests_properties(deepstream_user_metadata_host_eos PROPERTIES
                     TIMEOUT 90 SKIP_REGULAR_EXPRESSION "(^|\n)SKIP: ")
