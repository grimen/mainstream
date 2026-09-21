find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvurisrcbin test_nvurisrcbin.c)
target_link_libraries(test_nvurisrcbin PRIVATE gstelements_urisrcbin)
target_compile_options(test_nvurisrcbin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvurisrcbin COMMAND test_nvurisrcbin)

add_executable(test_nvurisrcbin_live test_nvurisrcbin_live.c)
target_link_libraries(test_nvurisrcbin_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvurisrcbin_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvurisrcbin_live gstnvurisrcbin gstnvv4l2dec gstnvvideoconvert gstnvv4l2enc)
add_test(NAME nvurisrcbin_live COMMAND test_nvurisrcbin_live)
set_tests_properties(nvurisrcbin_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
