# packet B3 — nvstreammux / nvstreamdemux
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_mux STATIC gstnvstreammux.c gstnvstreamdemux.c mux_blit.c)
target_include_directories(gstelements_mux PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_mux PUBLIC PkgConfig::GST nvds_meta nvdsgst_meta nvbufsurface)
target_compile_options(gstelements_mux PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_mux PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvmultistream MODULE plugin.c)
target_link_libraries(gstnvmultistream PRIVATE gstelements_mux)
set_target_properties(gstnvmultistream PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
