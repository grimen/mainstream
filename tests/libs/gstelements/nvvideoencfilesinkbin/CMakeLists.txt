# nvvideoencfilesinkbin loaded from the build's plugin directory, as the stock
# apps create it by factory name.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ENCFILESINKBIN_TEST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_nvvideoencfilesinkbin test_nvvideoencfilesinkbin.c)
target_link_libraries(test_nvvideoencfilesinkbin PRIVATE PkgConfig::ENCFILESINKBIN_TEST_GST)
target_compile_options(test_nvvideoencfilesinkbin PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvvideoencfilesinkbin gstnvvideoencfilesinkbin)
add_test(NAME nvvideoencfilesinkbin COMMAND test_nvvideoencfilesinkbin)
set_tests_properties(nvvideoencfilesinkbin PROPERTIES
    TIMEOUT 180 SKIP_REGULAR_EXPRESSION "^SKIP"
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_definitions(test_nvvideoencfilesinkbin PRIVATE
                           ENCFILESINKBIN_PLUGIN="$<TARGET_FILE:gstnvvideoencfilesinkbin>")
