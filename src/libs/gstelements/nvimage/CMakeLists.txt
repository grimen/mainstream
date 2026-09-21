# nvjpegdec/nvjpegenc + nvimagedec/nvimageenc — VA jpeg / host jpeg / png wraps
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvimage STATIC gstnvimage.c gstnvjpeg.c gstnvstill.c)
target_include_directories(gstelements_nvimage PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvimage PUBLIC PkgConfig::GST)
target_compile_options(gstelements_nvimage PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvimage PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvimage MODULE plugin.c)
target_link_libraries(gstnvimage PRIVATE gstelements_nvimage)
set_target_properties(gstnvimage PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
