find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvdssr test_nvdssr.c)
target_link_libraries(test_nvdssr PRIVATE gstelements_nvdssr)
target_compile_options(test_nvdssr PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdssr COMMAND test_nvdssr)
set_tests_properties(nvdssr PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

# StartTime history, key-frame start, callback info, A/V, re-arm.
add_executable(test_nvdssr_history test_nvdssr_history.c)
target_link_libraries(test_nvdssr_history PRIVATE gstelements_nvdssr)
target_compile_options(test_nvdssr_history PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdssr_history COMMAND test_nvdssr_history)
set_tests_properties(nvdssr_history PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP")

# Same contract with the gst-plugins-good muxers hidden: the in-tree MP4/MKV writer (sr_mux.c) must
# produce equivalent clips.
add_test(NAME nvdssr_history_fallback_mux COMMAND test_nvdssr_history --no-plugin-muxers)
set_tests_properties(nvdssr_history_fallback_mux PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION
                                                            "^SKIP")

# In-tree MP4/MKV writer (sr_mux.c) on its own, plugin muxers hidden.
add_executable(test_nvdssr_mux test_nvdssr_mux.c)
target_link_libraries(test_nvdssr_mux PRIVATE gstelements_nvdssr)
target_compile_options(test_nvdssr_mux PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvdssr_mux PRIVATE -Wl,--wrap=gst_buffer_map)
add_test(NAME nvdssr_mux COMMAND test_nvdssr_mux)
set_tests_properties(nvdssr_mux PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP")

# Life-cycle edges: Stop before any frame, stream EOS, default dir, Destroy.
add_executable(test_nvdssr_lifecycle test_nvdssr_lifecycle.c)
target_link_libraries(test_nvdssr_lifecycle PRIVATE gstelements_nvdssr)
target_compile_options(test_nvdssr_lifecycle PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdssr_lifecycle COMMAND test_nvdssr_lifecycle)
set_tests_properties(nvdssr_lifecycle PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP")
add_test(NAME nvdssr_lifecycle_fallback_mux COMMAND test_nvdssr_lifecycle --no-plugin-muxers)
set_tests_properties(nvdssr_lifecycle_fallback_mux PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION
                                                              "^SKIP")

add_executable(test_nvdssr_faults test_nvdssr_faults.c)
target_link_libraries(test_nvdssr_faults PRIVATE gstelements_nvdssr)
target_compile_options(test_nvdssr_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvdssr_faults
    PRIVATE
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_element_link
    -Wl,--wrap=gst_pad_link
    -Wl,--wrap=gst_nvdssr_make_muxer
    -Wl,--wrap=gst_element_set_state
    -Wl,--wrap=gst_element_sync_state_with_parent
    -Wl,--wrap=gst_pad_chain)
add_test(NAME nvdssr_faults COMMAND test_nvdssr_faults)
set_tests_properties(nvdssr_faults PROPERTIES TIMEOUT 60)
