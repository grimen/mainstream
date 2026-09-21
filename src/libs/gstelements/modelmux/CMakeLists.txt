# nvdsmodelmux — join NvDsBatchMeta object lists from two sinks (CLOSED-SET name)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
add_library(gstelements_modelmux STATIC gstnvdsmodelmux.c)
target_include_directories(gstelements_modelmux PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_modelmux PUBLIC PkgConfig::GST nvdsgst_meta)
target_compile_options(gstelements_modelmux PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_modelmux PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdsmodelmux MODULE plugin.c)
target_link_libraries(gstnvdsmodelmux PRIVATE gstelements_modelmux)
set_target_properties(gstnvdsmodelmux PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
