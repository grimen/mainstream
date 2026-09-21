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
