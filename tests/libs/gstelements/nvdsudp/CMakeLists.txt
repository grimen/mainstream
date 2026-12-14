find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvdsudp test_nvdsudp.c)
target_link_libraries(test_nvdsudp PRIVATE gstelements_nvdsudp)
target_compile_options(test_nvdsudp PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsudp COMMAND test_nvdsudp)
set_tests_properties(nvdsudp PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")

# Network contract on loopback, once with the default inner udpsrc/udpsink and once with them hidden
# from the registry (GSocket fallback inner).
add_executable(test_nvdsudp_net test_nvdsudp_net.c)
target_link_libraries(test_nvdsudp_net PRIVATE gstelements_nvdsudp)
target_compile_options(test_nvdsudp_net PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsudp_net COMMAND test_nvdsudp_net)
add_test(NAME nvdsudp_net_gio COMMAND test_nvdsudp_net gio)
set_tests_properties(nvdsudp_net nvdsudp_net_gio PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION
                                                            "^SKIP")

# The built plugin module loads and provides the DS element names.
add_executable(test_nvdsudp_plugin test_nvdsudp_plugin.c)
target_link_libraries(test_nvdsudp_plugin PRIVATE PkgConfig::GST)
target_compile_options(test_nvdsudp_plugin PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdsudp_plugin gstnvdsudp)
add_test(NAME nvdsudp_plugin COMMAND test_nvdsudp_plugin $<TARGET_FILE:gstnvdsudp>)
set_tests_properties(nvdsudp_plugin PROPERTIES TIMEOUT 30)

pkg_check_modules(GSTBASE REQUIRED IMPORTED_TARGET gstreamer-base-1.0 gio-2.0)
add_executable(test_nvdsudp_faults test_nvdsudp_faults.c)
target_link_libraries(test_nvdsudp_faults PRIVATE gstelements_nvdsudp PkgConfig::GSTBASE
                                                  ${CMAKE_DL_LIBS})
target_compile_definitions(test_nvdsudp_faults PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvdsudp>")
target_compile_options(test_nvdsudp_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvdsudp_faults
    PRIVATE
    -Wl,--wrap=g_socket_new
    -Wl,--wrap=gst_buffer_new_allocate
    -Wl,--wrap=gst_buffer_map
    -Wl,--wrap=g_socket_receive
    -Wl,--wrap=gst_bin_add
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_element_register
    -Wl,--wrap=gst_uri_get_location
    -Wl,--wrap=gst_ghost_pad_set_target)
add_dependencies(test_nvdsudp_faults gstnvdsudp)
add_test(NAME nvdsudp_faults COMMAND test_nvdsudp_faults)
set_tests_properties(nvdsudp_faults PROPERTIES TIMEOUT 30)
