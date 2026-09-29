find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvdsucx test_nvdsucx.c)
target_link_libraries(test_nvdsucx PRIVATE gstelements_nvdsucx)
target_compile_options(test_nvdsucx PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx COMMAND test_nvdsucx)

add_executable(test_nvdsucx_live test_nvdsucx_live.c)
target_link_libraries(test_nvdsucx_live PRIVATE gstelements_nvdsucx)
target_compile_options(test_nvdsucx_live PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_live COMMAND test_nvdsucx_live)
set_tests_properties(nvdsucx_live PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")

pkg_check_modules(GST_APP REQUIRED IMPORTED_TARGET gstreamer-app-1.0)
add_executable(test_nvdsucx_surface test_nvdsucx_surface.c)
target_link_libraries(test_nvdsucx_surface PRIVATE gstelements_nvdsucx nvbufsurface
                                                   PkgConfig::GST_APP)
target_compile_options(test_nvdsucx_surface PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_surface COMMAND test_nvdsucx_surface)
set_tests_properties(nvdsucx_surface PROPERTIES TIMEOUT 20 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvdsucx_multi test_nvdsucx_multi.c)
target_link_libraries(test_nvdsucx_multi PRIVATE gstelements_nvdsucx)
target_compile_options(test_nvdsucx_multi PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_multi COMMAND test_nvdsucx_multi)
set_tests_properties(nvdsucx_multi PROPERTIES TIMEOUT 10 SKIP_REGULAR_EXPRESSION "^SKIP")
