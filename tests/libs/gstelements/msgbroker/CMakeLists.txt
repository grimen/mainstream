find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_gst_nvmsgbroker test_gst_nvmsgbroker.c)
target_link_libraries(test_gst_nvmsgbroker PRIVATE PkgConfig::GST)
target_compile_definitions(test_gst_nvmsgbroker PRIVATE
                           GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvmsgbroker PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgbroker gstnvmsgbroker)
add_test(NAME gst_nvmsgbroker COMMAND test_gst_nvmsgbroker)
set_tests_properties(gst_nvmsgbroker PROPERTIES ENVIRONMENT
                     "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
