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
