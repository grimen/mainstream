find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_nvdsanalytics_live test_nvdsanalytics_live.c)
target_include_directories(test_nvdsanalytics_live PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_nvdsanalytics_live PRIVATE PkgConfig::GST nvdsgst_meta)
target_compile_definitions(test_nvdsanalytics_live
                           PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_nvdsanalytics_live PRIVATE -Wall -Wextra -Werror)
if(TARGET gstnvdsanalytics AND TARGET gstnvmultistream)
    add_dependencies(test_nvdsanalytics_live gstnvdsanalytics gstnvmultistream)
endif()
add_test(NAME analytics_live COMMAND test_nvdsanalytics_live)
set_tests_properties(
    analytics_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                              "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
