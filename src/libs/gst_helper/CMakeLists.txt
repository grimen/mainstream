find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET glib-2.0 gstreamer-1.0)
add_library(gst_helper STATIC nvdsgst_helper.c)
target_include_directories(gst_helper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(gst_helper PUBLIC PkgConfig::DEPS)
target_compile_options(gst_helper PRIVATE -Wall -Wextra -Werror)
# A10 part 2: latency shared-memory family — PORTED (not clean-room): the
# implementation is open in the fork's nvds_rest_server (Apache-2.0, attribution
# preserved in file headers). Header-decl scan missed it (not under includes/).
add_library(gst_helper_latency STATIC nvds_rest_metrics.cpp)
target_include_directories(gst_helper_latency PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(gst_helper_latency PRIVATE -Wall -Wextra -Wno-deprecated-declarations -Wno-missing-field-initializers)
target_link_libraries(gst_helper_latency PUBLIC PkgConfig::DEPS)
