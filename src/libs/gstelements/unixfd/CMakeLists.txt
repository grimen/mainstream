# nvunixfdsrc / nvunixfdsink — OSS unixfdsrc/sink wrap (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0
                  gstreamer-allocators-1.0 gstreamer-video-1.0 gio-2.0)
add_library(gstelements_unixfd STATIC gstnvunixfd.c)
target_include_directories(gstelements_unixfd PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_unixfd PUBLIC PkgConfig::GST nvbuf_fdmap)
target_compile_options(gstelements_unixfd PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_unixfd PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvunixfd MODULE plugin.c)
target_link_libraries(gstnvunixfd PRIVATE gstelements_unixfd)
set_target_properties(gstnvunixfd PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
# tests/fixtures/ipc_super_resolution/manifest.json pins gstnvunixfd.so.
mainstream_reproducible_artifact(gstelements_unixfd gstnvunixfd)
