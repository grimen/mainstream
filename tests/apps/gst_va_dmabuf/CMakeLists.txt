# gst-va-dmabuf live — mux → convert → nvinfer carries a real VA/DMABUF surface
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
add_executable(test_gst_va_dmabuf test_gst_va_dmabuf.c)
target_link_libraries(test_gst_va_dmabuf PRIVATE PkgConfig::GST nvbufsurface)
target_include_directories(test_gst_va_dmabuf PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_gst_va_dmabuf PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_gst_va_dmabuf PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>")
add_dependencies(test_gst_va_dmabuf gstnvvideoconvert gstnvmultistream gstnvinfer)
add_test(NAME gst_va_dmabuf_live COMMAND test_gst_va_dmabuf)
set_tests_properties(gst_va_dmabuf_live PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP")
