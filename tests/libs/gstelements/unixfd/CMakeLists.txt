find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-allocators-1.0)

add_executable(test_nvunixfd test_nvunixfd.c)
target_link_libraries(test_nvunixfd PRIVATE gstelements_unixfd PkgConfig::GST)
target_compile_options(test_nvunixfd PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvunixfd COMMAND test_nvunixfd)
set_tests_properties(nvunixfd PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")
