# nvreplay — DS 9.1 MOT-label replay transform (#342) + nvreplaysrc, the
# #260 nvurisrcbin/filesrc file-URI loop source (mainstream-only factory)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvreplay STATIC gstnvreplay.c gstnvreplaysrc.c)
target_include_directories(gstelements_nvreplay PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvreplay PUBLIC PkgConfig::GST nvdsgst_meta)
target_compile_options(gstelements_nvreplay PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvreplay PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvreplay MODULE plugin.c)
target_link_libraries(gstnvreplay PRIVATE gstelements_nvreplay)
set_target_properties(gstnvreplay PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
