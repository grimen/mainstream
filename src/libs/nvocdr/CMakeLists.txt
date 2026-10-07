find_package(PkgConfig REQUIRED)
pkg_check_modules(NVOCDR_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0 glib-2.0)

add_library(nvocdr_impl SHARED nvocdr_impl.c)
set_target_properties(nvocdr_impl PROPERTIES OUTPUT_NAME nvocdr_impl PREFIX "lib")
target_compile_definitions(nvocdr_impl PRIVATE __HIP_PLATFORM_AMD__=1)
target_include_directories(nvocdr_impl PRIVATE /opt/rocm/include
                           ${CMAKE_CURRENT_SOURCE_DIR}/../gstelements/videotemplate)
target_compile_options(nvocdr_impl PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nvocdr_impl PRIVATE PkgConfig::NVOCDR_GST nvdsgst_meta nvds_meta
                      /opt/rocm/lib/libamdhip64.so)
