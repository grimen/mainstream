# nvurisrcbin — uridecodebin + nvv4l2decoder wrap (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_urisrcbin STATIC gstnvurisrcbin.c)
target_include_directories(gstelements_urisrcbin PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_urisrcbin PUBLIC PkgConfig::GST gstelements_nvdssr)
target_compile_options(gstelements_urisrcbin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_urisrcbin PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvurisrcbin MODULE plugin.c)
target_link_libraries(gstnvurisrcbin PRIVATE gstelements_urisrcbin)
set_target_properties(gstnvurisrcbin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
