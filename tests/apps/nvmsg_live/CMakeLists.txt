find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_nvmsg_live test_nvmsg_live.c)
target_link_libraries(test_nvmsg_live PRIVATE PkgConfig::GST)
target_compile_definitions(test_nvmsg_live PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_nvmsg_live PRIVATE -Wall -Wextra -Werror)
add_executable(test_nvmsg_payload_live test_nvmsg_payload_live.c)
target_link_libraries(test_nvmsg_payload_live PRIVATE PkgConfig::GST)
target_compile_definitions(test_nvmsg_payload_live PRIVATE
                           GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_nvmsg_payload_live PRIVATE -Wall -Wextra -Werror)
if(TARGET gstnvmsgconv AND TARGET gstnvmsgbroker)
    add_dependencies(test_nvmsg_live gstnvmsgconv gstnvmsgbroker)
    add_dependencies(test_nvmsg_payload_live gstnvmsgconv gstnvmsgbroker)
endif()
add_test(NAME nvmsg_live COMMAND test_nvmsg_live)
set_tests_properties(
    nvmsg_live PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                          "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
add_test(NAME nvmsg_payload_live COMMAND test_nvmsg_payload_live)
set_tests_properties(
    nvmsg_payload_live PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                  "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
