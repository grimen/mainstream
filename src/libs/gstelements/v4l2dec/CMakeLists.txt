# nvv4l2decoder — VA / avdec_h264 / dummy (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_v4l2dec STATIC gstnvv4l2dec.c)
target_include_directories(gstelements_v4l2dec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_v4l2dec PUBLIC PkgConfig::GST)
target_compile_options(gstelements_v4l2dec PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_v4l2dec PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvv4l2dec MODULE plugin.c)
target_link_libraries(gstnvv4l2dec PRIVATE gstelements_v4l2dec)
set_target_properties(gstnvv4l2dec PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
