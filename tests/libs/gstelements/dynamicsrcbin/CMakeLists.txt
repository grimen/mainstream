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

# #340: DS 9.1 parity — source meta on buffers + custom event sequence (CPU)
add_executable(test_nvdynamicsrcbin_parity test_nvdynamicsrcbin_parity.c)
target_link_libraries(test_nvdynamicsrcbin_parity PRIVATE PkgConfig::GST nvdsgst_meta)
target_compile_options(test_nvdynamicsrcbin_parity PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdynamicsrcbin_parity gstnvdynamicsrcbin gstnvurisrcbin gstnvv4l2dec
                 gstnvvideoconvert)
add_test(NAME nvdynamicsrcbin_parity COMMAND test_nvdynamicsrcbin_parity)
set_tests_properties(nvdynamicsrcbin_parity PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
