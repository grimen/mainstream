# gst-nvdssr — smart-record cache → MP4/MKV (frozen includes/gst-nvdssr.h)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0
                  gstreamer-pbutils-1.0)
add_library(gstelements_nvdssr STATIC gstnvdssr.c sr_mux.c)
target_include_directories(gstelements_nvdssr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                                                     ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(gstelements_nvdssr PUBLIC PkgConfig::GST)
target_compile_options(gstelements_nvdssr PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvdssr PROPERTIES POSITION_INDEPENDENT_CODE ON)
