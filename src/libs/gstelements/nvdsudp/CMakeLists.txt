# nvdsudpsrc / nvdsudpsink — udpsrc/udpsink wrap, Rivermax no-op (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gio-2.0)
add_library(gstelements_nvdsudp STATIC gstnvdsudp.c udp_gio.c)
target_include_directories(gstelements_nvdsudp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvdsudp PUBLIC PkgConfig::GST)
target_compile_options(gstelements_nvdsudp PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvdsudp PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdsudp MODULE plugin.c)
target_link_libraries(gstnvdsudp PRIVATE gstelements_nvdsudp)
set_target_properties(gstnvdsudp PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
