find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvdssr test_nvdssr.c)
target_link_libraries(test_nvdssr PRIVATE gstelements_nvdssr)
target_compile_options(test_nvdssr PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdssr COMMAND test_nvdssr)
set_tests_properties(nvdssr PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
