find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_gst_nvdsanalytics test_gst_nvdsanalytics.c)
target_link_libraries(test_gst_nvdsanalytics PRIVATE PkgConfig::GST)
target_compile_definitions(test_gst_nvdsanalytics PRIVATE
                           GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvdsanalytics PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvdsanalytics gstnvdsanalytics)
add_test(NAME gst_nvdsanalytics COMMAND test_gst_nvdsanalytics)
set_tests_properties(gst_nvdsanalytics PROPERTIES ENVIRONMENT
                     "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
