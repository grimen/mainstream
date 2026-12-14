find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTVIDEO REQUIRED IMPORTED_TARGET gstreamer-video-1.0)
add_executable(test_nvdsgst_meta test_nvdsgst_meta.c)
target_include_directories(test_nvdsgst_meta
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvdsgst_meta PRIVATE nvdsgst_meta nvds_meta PkgConfig::GSTVIDEO)
target_compile_options(test_nvdsgst_meta PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvdsgst_meta PRIVATE -Wl,--wrap=gst_buffer_add_meta
                    -Wl,--wrap=gst_meta_api_type_register -Wl,--wrap=gst_meta_register)
add_test(NAME nvdsgst_meta COMMAND test_nvdsgst_meta)
