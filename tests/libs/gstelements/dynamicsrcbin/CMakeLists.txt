find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvdynamicsrcbin test_nvdynamicsrcbin.c)
target_link_libraries(test_nvdynamicsrcbin PRIVATE gstelements_dynamicsrcbin)
target_compile_options(test_nvdynamicsrcbin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdynamicsrcbin COMMAND test_nvdynamicsrcbin)

add_executable(test_nvdynamicsrcbin_live test_nvdynamicsrcbin_live.c)
target_link_libraries(test_nvdynamicsrcbin_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvdynamicsrcbin_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdynamicsrcbin_live gstnvdynamicsrcbin gstnvurisrcbin gstnvv4l2dec
                 gstnvvideoconvert gstnvv4l2enc)
add_test(NAME nvdynamicsrcbin_live COMMAND test_nvdynamicsrcbin_live)
set_tests_properties(
    nvdynamicsrcbin_live PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# DS 9.1 parity — source meta on buffers + custom event sequence (CPU)
add_executable(test_nvdynamicsrcbin_parity test_nvdynamicsrcbin_parity.c)
target_link_libraries(test_nvdynamicsrcbin_parity PRIVATE PkgConfig::GST nvdsgst_meta)
target_compile_options(test_nvdynamicsrcbin_parity PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdynamicsrcbin_parity gstnvdynamicsrcbin gstnvurisrcbin gstnvv4l2dec
                 gstnvvideoconvert)
add_test(NAME nvdynamicsrcbin_parity COMMAND test_nvdynamicsrcbin_parity)
set_tests_properties(
    nvdynamicsrcbin_parity PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                      "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nvdynamicsrcbin_faults test_nvdynamicsrcbin_faults.c)
target_link_libraries(test_nvdynamicsrcbin_faults PRIVATE gstelements_dynamicsrcbin nvdsgst_meta dl)
target_compile_options(test_nvdynamicsrcbin_faults PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdynamicsrcbin_faults
                           PRIVATE "DYNSRC_PLUGIN_SO=\"$<TARGET_FILE:gstnvdynamicsrcbin>\"")
target_link_options(
    test_nvdynamicsrcbin_faults
    PRIVATE
    -Wl,--wrap=gst_element_factory_find
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_buffer_add_nvds_meta
    -Wl,--wrap=gst_pad_add_probe
    -Wl,--wrap=g_signal_connect_data
    -Wl,--wrap=gst_element_get_static_pad
    -Wl,--wrap=gst_pad_link
    -Wl,--wrap=gst_element_register)
add_dependencies(test_nvdynamicsrcbin_faults gstnvdynamicsrcbin gstnvurisrcbin)
add_test(NAME nvdynamicsrcbin_faults COMMAND test_nvdynamicsrcbin_faults)
set_tests_properties(
    nvdynamicsrcbin_faults PROPERTIES TIMEOUT 60 ENVIRONMENT
                                      "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
