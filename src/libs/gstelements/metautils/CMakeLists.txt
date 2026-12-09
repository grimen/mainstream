# nvdsmetainsert / nvdsmetaextract — CPU SEI serialize of NvDs object meta
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0
                  gstreamer-audio-1.0)
add_library(gstnvdsseimeta SHARED gstnvdsseimeta.c gstnvdsseimeta_cpp.cpp)
target_include_directories(gstnvdsseimeta PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(gstnvdsseimeta PUBLIC PkgConfig::GST)
target_compile_options(gstnvdsseimeta PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstnvdsseimeta PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs)
install(TARGETS gstnvdsseimeta LIBRARY DESTINATION lib)

add_library(gstelements_metautils STATIC meta_serialize.c gstnvdsmetainsert.c
            gstnvdsmetaextract.c)
target_include_directories(gstelements_metautils PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_metautils PUBLIC PkgConfig::GST nvdsgst_meta gstnvdsseimeta ${CMAKE_DL_LIBS})
target_compile_options(gstelements_metautils PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_metautils PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdsmetautils MODULE plugin.c)
target_link_libraries(gstnvdsmetautils PRIVATE gstelements_metautils)
set_target_properties(gstnvdsmetautils PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
