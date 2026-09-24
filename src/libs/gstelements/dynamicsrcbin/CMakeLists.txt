# nvdynamicsrcbin — programmatic add/remove sources (DS 9.1 nvdsdynamicsrcbin names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
add_library(gstelements_dynamicsrcbin STATIC gstnvdynamicsrcbin.c)
target_include_directories(gstelements_dynamicsrcbin PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_dynamicsrcbin PUBLIC PkgConfig::GST nvdsgst_meta)
target_compile_options(gstelements_dynamicsrcbin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_dynamicsrcbin PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvdynamicsrcbin MODULE plugin.c)
target_link_libraries(gstnvdynamicsrcbin PRIVATE gstelements_dynamicsrcbin)
set_target_properties(gstnvdynamicsrcbin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
