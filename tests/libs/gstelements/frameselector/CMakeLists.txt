find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
add_executable(test_nvdsframeselector test_nvdsframeselector.c)
target_link_libraries(test_nvdsframeselector PRIVATE gstelements_frameselector PkgConfig::GST)
target_compile_options(test_nvdsframeselector PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsframeselector COMMAND test_nvdsframeselector)
set_tests_properties(nvdsframeselector PROPERTIES TIMEOUT 30)

pkg_check_modules(FS_GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvdsframeselector_faults test_nvdsframeselector_faults.c)
target_link_libraries(test_nvdsframeselector_faults PRIVATE gstelements_frameselector
                                                            PkgConfig::FS_GSTCHECK ${CMAKE_DL_LIBS})
target_compile_definitions(test_nvdsframeselector_faults
                           PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvdsframeselector>")
target_compile_options(test_nvdsframeselector_faults PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdsframeselector_faults gstnvdsframeselector)
add_test(NAME nvdsframeselector_faults COMMAND test_nvdsframeselector_faults)
set_tests_properties(nvdsframeselector_faults PROPERTIES TIMEOUT 30)
