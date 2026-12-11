# packet B5 — nvv4l2h264enc / nvv4l2h265enc / nvv4l2h26xenc
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_v4l2enc STATIC gstnvv4l2enc.c)
target_include_directories(gstelements_v4l2enc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_v4l2enc PUBLIC PkgConfig::GST m)
target_compile_options(gstelements_v4l2enc PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_v4l2enc PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvv4l2enc MODULE plugin.c)
target_link_libraries(gstnvv4l2enc PRIVATE gstelements_v4l2enc)
set_target_properties(gstnvv4l2enc PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
