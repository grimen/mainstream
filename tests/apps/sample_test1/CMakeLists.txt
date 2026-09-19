# sample-app e2e — deepstream-test1 shape (issue #65)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0)
add_executable(test_sample_test1_e2e test_sample_test1_e2e.c)
target_link_libraries(test_sample_test1_e2e PRIVATE PkgConfig::GSTAPP nvdsgst_meta nvds_meta)
target_include_directories(test_sample_test1_e2e PRIVATE
                           ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_sample_test1_e2e PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_sample_test1_e2e PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>")
add_dependencies(test_sample_test1_e2e gstnvvideoconvert gstnvmultistream gstnvdsosd gstnvv4l2enc)
add_test(NAME sample_test1_e2e COMMAND test_sample_test1_e2e)
