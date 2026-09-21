# nvarguscamerasrc — v4l2src wrap (DS 9.1 names; libcamera optional)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvarguscamerasrc STATIC gstnvarguscamerasrc.c)
target_include_directories(gstelements_nvarguscamerasrc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvarguscamerasrc PUBLIC PkgConfig::GST)
target_compile_options(gstelements_nvarguscamerasrc PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvarguscamerasrc PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvarguscamerasrc MODULE plugin.c)
target_link_libraries(gstnvarguscamerasrc PRIVATE gstelements_nvarguscamerasrc)
set_target_properties(gstnvarguscamerasrc PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
