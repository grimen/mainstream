find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
add_executable(test_nvdsmodelmux test_nvdsmodelmux.c)
target_link_libraries(test_nvdsmodelmux PRIVATE gstelements_modelmux PkgConfig::GST)
target_compile_options(test_nvdsmodelmux PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsmodelmux COMMAND test_nvdsmodelmux)
set_tests_properties(nvdsmodelmux PROPERTIES TIMEOUT 30)

pkg_check_modules(MM_GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvdsmodelmux_faults test_nvdsmodelmux_faults.c)
target_link_libraries(test_nvdsmodelmux_faults PRIVATE gstelements_modelmux PkgConfig::MM_GSTCHECK
                                                       nvdsgst_meta ${CMAKE_DL_LIBS})
target_include_directories(test_nvdsmodelmux_faults PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_nvdsmodelmux_faults
                           PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvdsmodelmux>")
target_compile_options(test_nvdsmodelmux_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvdsmodelmux_faults PRIVATE -Wl,--wrap=gst_iterator_next
                    -Wl,--wrap=gst_aggregator_pad_pop_buffer)
add_dependencies(test_nvdsmodelmux_faults gstnvdsmodelmux)
add_test(NAME nvdsmodelmux_faults COMMAND test_nvdsmodelmux_faults)
set_tests_properties(nvdsmodelmux_faults PROPERTIES TIMEOUT 30)
