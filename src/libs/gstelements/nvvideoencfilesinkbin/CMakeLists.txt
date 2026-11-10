find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_library(gstnvvideoencfilesinkbin MODULE gstnvvideoencfilesinkbin.c)
target_link_libraries(gstnvvideoencfilesinkbin PRIVATE PkgConfig::GST)
target_compile_options(gstnvvideoencfilesinkbin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstnvvideoencfilesinkbin PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY
                                                                    ${CMAKE_BINARY_DIR}/gst-plugins)
add_dependencies(gstnvvideoencfilesinkbin gstnvv4l2enc)
