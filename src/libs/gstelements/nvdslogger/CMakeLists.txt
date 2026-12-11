# nvdslogger — in-place FPS and latency logger (DS 9.1 name). Counts frames per
# stream from NvDsBatchMeta and prints FPS when show-fps is set. It does not
# copy the frame.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
add_library(gstelements_nvdslogger STATIC gstnvdslogger.c)
target_include_directories(gstelements_nvdslogger PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvdslogger PUBLIC PkgConfig::GST nvdsgst_meta gst_helper)
target_compile_options(gstelements_nvdslogger PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvdslogger PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdslogger MODULE plugin.c)
target_link_libraries(gstnvdslogger PRIVATE gstelements_nvdslogger)
set_target_properties(gstnvdslogger PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
