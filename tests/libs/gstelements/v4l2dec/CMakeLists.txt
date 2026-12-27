add_executable(test_nvv4l2dec test_nvv4l2dec.c)
target_link_libraries(test_nvv4l2dec PRIVATE gstelements_v4l2dec)
target_compile_options(test_nvv4l2dec PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvv4l2dec COMMAND test_nvv4l2dec)

add_executable(test_nvv4l2dec_default test_nvv4l2dec_default.c)
target_link_libraries(test_nvv4l2dec_default PRIVATE gstelements_v4l2dec)
target_compile_options(test_nvv4l2dec_default PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvv4l2dec_default COMMAND test_nvv4l2dec_default)

add_executable(test_nvv4l2dec_va test_nvv4l2dec_va.c)
target_link_libraries(test_nvv4l2dec_va PRIVATE gstelements_v4l2dec)
target_compile_options(test_nvv4l2dec_va PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvv4l2dec_va COMMAND test_nvv4l2dec_va)
set_tests_properties(nvv4l2dec_va PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

find_package(PkgConfig REQUIRED)
pkg_check_modules(NVMM_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
pkg_check_modules(NVMM_GSTALLOC REQUIRED IMPORTED_TARGET gstreamer-allocators-1.0)
add_executable(test_nvmm_decode_pad test_nvmm_decode_pad.c)
target_link_libraries(test_nvmm_decode_pad PRIVATE PkgConfig::NVMM_GST PkgConfig::NVMM_GSTALLOC)
target_compile_options(test_nvmm_decode_pad PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvmm_decode_pad
                           PRIVATE MAINSTREAM_REPO_ROOT="${CMAKE_SOURCE_DIR}/..")
add_dependencies(test_nvmm_decode_pad gstnvv4l2dec gstnvurisrcbin gstnvvideoconvert)
add_test(NAME nvmm_decoder_caps COMMAND test_nvmm_decode_pad decoder)
add_test(NAME nvmm_urisrcbin COMMAND test_nvmm_decode_pad urisrcbin)
add_test(NAME nvmm_cb_newpad COMMAND test_nvmm_decode_pad cb_newpad)
set_tests_properties(
    nvmm_decoder_caps nvmm_urisrcbin nvmm_cb_newpad
    PROPERTIES TIMEOUT 90 LABELS hardware ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nvv4l2dec_faults test_nvv4l2dec_faults.c)
target_link_libraries(test_nvv4l2dec_faults PRIVATE gstelements_v4l2dec dl)
target_compile_options(test_nvv4l2dec_faults PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvv4l2dec_faults
    PRIVATE V4L2DEC_PLUGIN_SO="${CMAKE_BINARY_DIR}/gst-plugins/gstnvv4l2dec.so")
target_link_options(
    test_nvv4l2dec_faults
    PRIVATE
    -Wl,--wrap=gst_element_factory_find
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_element_factory_can_sink_any_caps
    -Wl,--wrap=gst_bin_add
    -Wl,--wrap=gst_element_link
    -Wl,--wrap=gst_ghost_pad_set_target
    -Wl,--wrap=gst_element_sync_state_with_parent
    -Wl,--wrap=gst_video_info_set_format
    -Wl,--wrap=gst_video_info_from_caps
    -Wl,--wrap=g_object_new
    -Wl,--wrap=gst_pad_add_probe
    -Wl,--wrap=gst_event_parse_caps
    -Wl,--wrap=nvbuf_fdmap_import
    -Wl,--wrap=nvbuf_fdmap_destroy)
add_dependencies(test_nvv4l2dec_faults gstnvv4l2dec)
add_test(NAME nvv4l2dec_faults COMMAND test_nvv4l2dec_faults)
set_tests_properties(nvv4l2dec_faults PROPERTIES TIMEOUT 60)
