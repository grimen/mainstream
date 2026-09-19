find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_library(pyds_shim SHARED pyds_shim.c)
set_target_properties(pyds_shim PROPERTIES
    OUTPUT_NAME pyds_shim
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/_shim
    POSITION_INDEPENDENT_CODE ON)
target_include_directories(pyds_shim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(pyds_shim PRIVATE nvds_meta nvdsgst_meta nvbufsurface
                      PkgConfig::GLIB PkgConfig::GST)
target_compile_options(pyds_shim PRIVATE -Wall -Wextra -Werror)
