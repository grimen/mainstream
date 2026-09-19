# packet B6 — nvdsosd
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_osd STATIC gstnvdsosd.c)
target_include_directories(gstelements_osd PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_osd PUBLIC PkgConfig::GST nvdsgst_meta)
target_compile_options(gstelements_osd PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_osd PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdsosd MODULE plugin.c)
target_link_libraries(gstnvdsosd PRIVATE gstelements_osd)
set_target_properties(gstnvdsosd PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
