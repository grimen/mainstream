# nveglglessink — waylandsink / autovideosink / glimagesink / fakesink
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_eglsink STATIC gstnveglglessink.c)
target_include_directories(gstelements_eglsink PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_eglsink PUBLIC PkgConfig::GST)
target_compile_options(gstelements_eglsink PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_eglsink PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnveglglessink MODULE plugin.c)
target_link_libraries(gstnveglglessink PRIVATE gstelements_eglsink)
set_target_properties(gstnveglglessink PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
