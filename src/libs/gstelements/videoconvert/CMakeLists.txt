# packet B2 — nvvideoconvert
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_videoconvert STATIC gstnvvideoconvert.c convert.c)
target_include_directories(gstelements_videoconvert PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_videoconvert PUBLIC PkgConfig::GST)
target_compile_options(gstelements_videoconvert PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_videoconvert PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvvideoconvert MODULE plugin.c)
target_link_libraries(gstnvvideoconvert PRIVATE gstelements_videoconvert)
set_target_properties(gstnvvideoconvert PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
