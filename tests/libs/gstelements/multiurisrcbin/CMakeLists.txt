find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvmultiurisrcbin test_nvmultiurisrcbin.c)
target_link_libraries(test_nvmultiurisrcbin PRIVATE gstelements_multiurisrcbin)
target_compile_options(test_nvmultiurisrcbin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmultiurisrcbin COMMAND test_nvmultiurisrcbin)

add_executable(test_nvmultiurisrcbin_live test_nvmultiurisrcbin_live.c)
target_link_libraries(test_nvmultiurisrcbin_live PRIVATE PkgConfig::GST nvdsgst_meta)
target_compile_options(test_nvmultiurisrcbin_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvmultiurisrcbin_live gstnvmultiurisrcbin gstnvurisrcbin gstnvmultistream
                 gstnvv4l2dec gstnvvideoconvert gstnvv4l2enc)
add_test(NAME nvmultiurisrcbin_live COMMAND test_nvmultiurisrcbin_live)
set_tests_properties(nvmultiurisrcbin_live PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
