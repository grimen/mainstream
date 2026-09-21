# packet dsexample — DS 9.1 example transform; CPU identity + optional custom-lib
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_dsexample STATIC gstdsexample.c)
target_include_directories(gstelements_dsexample PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_dsexample PUBLIC PkgConfig::GST nvdscustomlib)
target_compile_options(gstelements_dsexample PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_dsexample PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstdsexample MODULE plugin.c)
target_link_libraries(gstdsexample PRIVATE gstelements_dsexample)
set_target_properties(gstdsexample PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
