find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvdynamicsrcbin test_nvdynamicsrcbin.c)
target_link_libraries(test_nvdynamicsrcbin PRIVATE gstelements_dynamicsrcbin)
target_compile_options(test_nvdynamicsrcbin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdynamicsrcbin COMMAND test_nvdynamicsrcbin)

add_executable(test_nvdynamicsrcbin_live test_nvdynamicsrcbin_live.c)
target_link_libraries(test_nvdynamicsrcbin_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvdynamicsrcbin_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdynamicsrcbin_live gstnvdynamicsrcbin gstnvurisrcbin gstnvv4l2dec
                 gstnvvideoconvert gstnvv4l2enc)
add_test(NAME nvdynamicsrcbin_live COMMAND test_nvdynamicsrcbin_live)
set_tests_properties(nvdynamicsrcbin_live PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
