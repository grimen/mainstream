# nvmultiurisrcbin — N × nvurisrcbin → nvstreammux + stream REST (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_multiurisrcbin STATIC gstnvmultiurisrcbin.c rest.c)
target_include_directories(gstelements_multiurisrcbin PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_multiurisrcbin PUBLIC PkgConfig::GST)
target_compile_options(gstelements_multiurisrcbin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_multiurisrcbin PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvmultiurisrcbin MODULE plugin.c)
target_link_libraries(gstnvmultiurisrcbin PRIVATE gstelements_multiurisrcbin)
set_target_properties(gstnvmultiurisrcbin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
