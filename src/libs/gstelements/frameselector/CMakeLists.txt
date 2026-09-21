# nvdsframeselector — keep every Nth buffer (CLOSED-SET name, clean-room)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
add_library(gstelements_frameselector STATIC gstnvdsframeselector.c)
target_include_directories(gstelements_frameselector PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_frameselector PUBLIC PkgConfig::GST)
target_compile_options(gstelements_frameselector PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_frameselector PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdsframeselector MODULE plugin.c)
target_link_libraries(gstnvdsframeselector PRIVATE gstelements_frameselector)
set_target_properties(gstnvdsframeselector PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
