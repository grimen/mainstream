add_executable(test_nvimgcodec test_nvimgcodec.c)
target_link_libraries(test_nvimgcodec PRIVATE nvimgcodec)
target_compile_options(test_nvimgcodec PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvimgcodec PRIVATE
                           NVIMGCODEC_FIXTURE_JPEG="${CMAKE_CURRENT_SOURCE_DIR}/rgb_32x24.jpg"
                           NVIMGCODEC_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nvimgcodec COMMAND test_nvimgcodec)
set_tests_properties(nvimgcodec PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")

# Failure paths: the implementation is compiled into the test and its calls
# into the allocator, stdio, libjpeg-turbo, libtiff and GStreamer are wrapped.
add_executable(test_nvimgcodec_faults test_nvimgcodec_faults.c)
target_link_libraries(test_nvimgcodec_faults PRIVATE nvimgcodec)
target_include_directories(test_nvimgcodec_faults PRIVATE
                           $<TARGET_PROPERTY:nvimgcodec,INCLUDE_DIRECTORIES>)
target_compile_definitions(test_nvimgcodec_faults PRIVATE
                           $<TARGET_PROPERTY:nvimgcodec,COMPILE_DEFINITIONS>
                           NVIMGCODEC_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(test_nvimgcodec_faults PRIVATE -Wall -Wextra -Werror)
set(_nvc_wraps malloc realloc free fseek fread tjInitDecompress tjDecompress2 tjInitCompress
    tjCompress2 tj3Init tj3InitVersion tj3Compress8 TIFFClientOpen TIFFWriteScanline gst_element_factory_find
    gst_parse_launch gst_bin_get_by_name gst_element_set_state gst_buffer_new_allocate
    gst_buffer_map gst_app_src_push_buffer gst_app_src_end_of_stream gst_app_sink_try_pull_sample
    gst_sample_get_caps gst_buffer_get_video_meta gst_video_info_set_format)
foreach(_w IN LISTS _nvc_wraps)
    target_link_options(test_nvimgcodec_faults PRIVATE "LINKER:--wrap=${_w}")
endforeach()
add_test(NAME nvimgcodec_faults COMMAND test_nvimgcodec_faults)
set_tests_properties(nvimgcodec_faults PROPERTIES TIMEOUT 60)
