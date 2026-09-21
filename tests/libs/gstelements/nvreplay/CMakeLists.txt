find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvreplay test_nvreplay.c)
target_link_libraries(test_nvreplay PRIVATE gstelements_nvreplay)
target_compile_options(test_nvreplay PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvreplay COMMAND test_nvreplay)

add_executable(test_nvreplay_live test_nvreplay_live.c)
target_link_libraries(test_nvreplay_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvreplay_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvreplay_live gstnvreplay gstnvurisrcbin gstnvv4l2dec)
add_test(NAME nvreplay_live COMMAND test_nvreplay_live)
set_tests_properties(nvreplay_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
