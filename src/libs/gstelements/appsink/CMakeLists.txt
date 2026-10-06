find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-app-1.0)
add_library(gstelements_appsink STATIC gstmsappsink.c)
target_include_directories(gstelements_appsink PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_appsink PUBLIC PkgConfig::GST)
target_compile_options(gstelements_appsink PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_appsink PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstmsappsink MODULE plugin.c)
target_link_libraries(gstmsappsink PRIVATE gstelements_appsink)
# Keep this .so out of the shared gst-plugins directory. Registering it as
# appsink replaces the stock feature in whichever registry scans that directory.
set_target_properties(gstmsappsink PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins-appsink)
