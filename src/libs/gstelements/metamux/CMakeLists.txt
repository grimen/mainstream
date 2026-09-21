# nvdsmetamux — CPU merge of NvDsBatchMeta from N sink pads (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_metamux STATIC gstnvdsmetamux.c)
target_include_directories(gstelements_metamux PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_metamux PUBLIC PkgConfig::GST nvdsgst_meta)
target_compile_options(gstelements_metamux PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_metamux PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdsmetamux MODULE plugin.c)
target_link_libraries(gstnvdsmetamux PRIVATE gstelements_metamux)
set_target_properties(gstnvdsmetamux PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
