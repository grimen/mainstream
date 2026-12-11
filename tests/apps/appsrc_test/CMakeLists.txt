# Run the shipped app with its upstream Makefile against mainstream libs.
get_filename_component(APPSRC_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_custom_target(deepstream_appsrc_test_host_run_deps ALL
                  DEPENDS ms_cudart nvdsgst_meta nvds_meta gstnvvideoconvert
                          gstnvmultistream gstnvinfer gstnvdsosd
                          gstnveglglessink)

add_test(NAME deepstream_appsrc_test_host_eos
         COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_appsrc_test_host.sh
                 $<TARGET_FILE_DIR:gstnvvideoconvert>
                 ${APPSRC_REPO_ROOT}
                 $<TARGET_FILE:nvdsgst_meta>
                 $<TARGET_FILE:nvds_meta>
                 $<TARGET_FILE:ms_cudart>)
set_tests_properties(deepstream_appsrc_test_host_eos PROPERTIES
                     TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
mainstream_archive_link_env(deepstream_appsrc_test_host_eos)
