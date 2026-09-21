find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvdsudp test_nvdsudp.c)
target_link_libraries(test_nvdsudp PRIVATE gstelements_nvdsudp)
target_compile_options(test_nvdsudp PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsudp COMMAND test_nvdsudp)
set_tests_properties(nvdsudp PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")
