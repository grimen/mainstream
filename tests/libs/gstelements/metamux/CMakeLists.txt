find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
add_executable(test_nvdsmetamux test_nvdsmetamux.c)
target_link_libraries(test_nvdsmetamux PRIVATE gstelements_metamux PkgConfig::GST)
target_compile_options(test_nvdsmetamux PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdsmetamux
                           PRIVATE "METAMUX_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
add_test(NAME nvdsmetamux COMMAND test_nvdsmetamux)
set_tests_properties(nvdsmetamux PROPERTIES TIMEOUT 30)

pkg_check_modules(GSTBASE REQUIRED IMPORTED_TARGET gstreamer-base-1.0)
add_executable(test_nvdsmetamux_faults test_nvdsmetamux_faults.c)
target_link_libraries(test_nvdsmetamux_faults PRIVATE gstelements_metamux PkgConfig::GST
                                                      PkgConfig::GSTBASE ${CMAKE_DL_LIBS})
target_include_directories(test_nvdsmetamux_faults PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_nvdsmetamux_faults
                           PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvdsmetamux>")
target_compile_options(test_nvdsmetamux_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvdsmetamux_faults PRIVATE -Wl,--wrap=gst_aggregator_pad_pop_buffer)
add_dependencies(test_nvdsmetamux_faults gstnvdsmetamux)
add_test(NAME nvdsmetamux_faults COMMAND test_nvdsmetamux_faults)
set_tests_properties(nvdsmetamux_faults PROPERTIES TIMEOUT 30)
