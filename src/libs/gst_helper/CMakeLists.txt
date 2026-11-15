find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET glib-2.0 gstreamer-1.0)
add_library(gst_helper STATIC nvdsgst_helper.c nvds_latency_meta.c nvevent.c nvmessage.c nvquery.c)
target_include_directories(gst_helper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(gst_helper PUBLIC PkgConfig::DEPS nvdsgst_meta nvbufsurface)
target_compile_options(gst_helper PRIVATE -Wall -Wextra -Werror)

# mainstream patch #911: shared helper for native Savant and pyds consumers.
add_library(nvdsgst_helper SHARED nvdsgst_helper.c nvds_latency_meta.c nvevent.c nvmessage.c
                                  nvquery.c)
target_include_directories(nvdsgst_helper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(nvdsgst_helper PUBLIC PkgConfig::DEPS nvdsgst_meta nvbufsurface)
target_compile_options(nvdsgst_helper PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdsgst_helper PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/libs")
