find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
pkg_check_modules(GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)

# DS 9.1 nvreplay: MOT-label replay transform
add_executable(test_nvreplay test_nvreplay.c)
target_link_libraries(test_nvreplay PRIVATE gstelements_nvreplay nvdsgst_meta PkgConfig::GSTCHECK m)
target_compile_options(test_nvreplay PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvreplay COMMAND test_nvreplay)
set_tests_properties(nvreplay PROPERTIES TIMEOUT 60)

# nvreplaysrc: the file-URI loop source, formerly named nvreplay
add_executable(test_nvreplaysrc test_nvreplaysrc.c)
target_link_libraries(test_nvreplaysrc PRIVATE gstelements_nvreplay)
target_compile_options(test_nvreplaysrc PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvreplaysrc COMMAND test_nvreplaysrc)

add_executable(test_nvreplaysrc_live test_nvreplaysrc_live.c)
target_link_libraries(test_nvreplaysrc_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvreplaysrc_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvreplaysrc_live gstnvreplay gstnvurisrcbin gstnvv4l2dec)
add_test(NAME nvreplaysrc_live COMMAND test_nvreplaysrc_live)
set_tests_properties(
    nvreplaysrc_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nvreplay_faults test_nvreplay_faults.c)
target_link_libraries(test_nvreplay_faults PRIVATE gstelements_nvreplay nvdsgst_meta dl)
target_compile_options(test_nvreplay_faults PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvreplay_faults
                           PRIVATE "NVREPLAY_PLUGIN_SO=\"$<TARGET_FILE:gstnvreplay>\"")
target_link_options(
    test_nvreplay_faults
    PRIVATE
    -Wl,--wrap=nvds_acquire_obj_meta_from_pool
    -Wl,--wrap=gst_element_register
    -Wl,--wrap=gst_element_factory_find
    -Wl,--wrap=gst_bin_add
    -Wl,--wrap=gst_element_link
    -Wl,--wrap=gst_ghost_pad_set_target
    -Wl,--wrap=gst_iterator_next
    -Wl,--wrap=gst_element_seek_simple
    -Wl,--wrap=gst_element_set_state
    -Wl,--wrap=g_signal_connect_data
    -Wl,--wrap=gst_pad_add_probe)
add_dependencies(test_nvreplay_faults gstnvreplay)
add_test(NAME nvreplay_faults COMMAND test_nvreplay_faults)
set_tests_properties(nvreplay_faults PROPERTIES TIMEOUT 60)
