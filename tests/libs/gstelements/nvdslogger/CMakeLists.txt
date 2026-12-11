# Contract tests for the nvdslogger element, loaded from its plugin module.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
add_executable(test_nvdslogger test_nvdslogger.c)
target_link_libraries(test_nvdslogger PRIVATE PkgConfig::GST nvdsgst_meta gst_helper)
target_compile_options(test_nvdslogger PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdslogger gstnvdslogger)
add_test(NAME nvdslogger COMMAND test_nvdslogger $<TARGET_FILE:gstnvdslogger>)
add_test(NAME nvdslogger_plugin_static
         COMMAND test_nvdslogger --static $<TARGET_FILE:gstnvdslogger>)
set_tests_properties(nvdslogger PROPERTIES TIMEOUT 60)
