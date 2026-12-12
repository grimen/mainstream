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

# Explicit hardware gate. No SKIP rule: unavailable hardware is a failure.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET gstelements_nvinfer_hip)
    find_package(hip REQUIRED HINTS /opt/rocm)
    pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-app-1.0)
    add_executable(test_gst_va_dmabuf_resident test_resident.c)
    target_link_libraries(test_gst_va_dmabuf_resident PRIVATE
        gstelements_mux gstelements_videoconvert gstelements_nvinfer PkgConfig::GSTAPP hip::host)
    target_compile_options(test_gst_va_dmabuf_resident PRIVATE -Wall -Wextra -Werror)
    target_link_options(test_gst_va_dmabuf_resident PRIVATE
        -Wl,--wrap=NvBufSurfaceMap -Wl,--wrap=gst_video_frame_map
        -Wl,--wrap=nvinfer_preproc_nv12_hip -Wl,--wrap=nvinfer_preproc_nv12_hip_async)
    set_target_properties(test_gst_va_dmabuf_resident PROPERTIES LINKER_LANGUAGE CXX)
    add_test(NAME gst_va_dmabuf_resident COMMAND test_gst_va_dmabuf_resident NV12 2)
    add_test(NAME gst_va_dmabuf_resident_rgba COMMAND test_gst_va_dmabuf_resident RGBA 2)
    add_test(NAME gst_va_dmabuf_resident_inplace COMMAND test_gst_va_dmabuf_resident NV12 0)
    add_test(NAME gst_va_dmabuf_resident_imported
             COMMAND test_gst_va_dmabuf_resident NV12 2 imported)
    add_test(NAME gst_va_dmabuf_resident_imported_rgba
             COMMAND test_gst_va_dmabuf_resident RGBA 2 imported)
    add_test(NAME gst_va_dmabuf_resident_imported_inplace
             COMMAND test_gst_va_dmabuf_resident NV12 0 imported)
    set_tests_properties(gst_va_dmabuf_resident gst_va_dmabuf_resident_rgba
        gst_va_dmabuf_resident_inplace gst_va_dmabuf_resident_imported
        gst_va_dmabuf_resident_imported_rgba gst_va_dmabuf_resident_imported_inplace
        PROPERTIES TIMEOUT 120 LABELS "hardware")
endif()
