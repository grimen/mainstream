add_executable(test_nvds_analytics test_nvds_analytics.cpp)
target_link_libraries(test_nvds_analytics PRIVATE nvds_analytics)
target_compile_options(test_nvds_analytics PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvds_analytics PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nvds_analytics COMMAND test_nvds_analytics)

# #352 — line crossing / direction: config groups, ctx results, meta fill.
add_executable(test_nvds_analytics_config test_nvds_analytics_config.cpp)
target_link_libraries(test_nvds_analytics_config PRIVATE nvds_analytics)
target_compile_definitions(test_nvds_analytics_config PRIVATE
    DS_SAMPLE_ANALYTICS_CFG="${CMAKE_SOURCE_DIR}/apps/sample_apps/deepstream-nvdsanalytics-test/config_nvdsanalytics.txt")
target_compile_options(test_nvds_analytics_config PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvds_analytics_config PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nvds_analytics_config COMMAND test_nvds_analytics_config)

add_executable(test_nvds_analytics_lc test_nvds_analytics_lc.cpp)
target_link_libraries(test_nvds_analytics_lc PRIVATE nvds_analytics)
target_compile_options(test_nvds_analytics_lc PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvds_analytics_lc PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nvds_analytics_lc COMMAND test_nvds_analytics_lc)

# Element end to end (mux -> injected tracked objects -> nvdsanalytics -> meta).
find_package(PkgConfig REQUIRED)
pkg_check_modules(ANALYTICS_TEST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_nvdsanalytics_lc_element test_nvdsanalytics_lc_element.cpp)
target_link_libraries(test_nvdsanalytics_lc_element PRIVATE PkgConfig::ANALYTICS_TEST_GST
                      nvdsgst_meta nvds_meta)
target_compile_definitions(test_nvdsanalytics_lc_element PRIVATE
                           GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_nvdsanalytics_lc_element PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvdsanalytics_lc_element PROPERTIES CXX_STANDARD 17
                      CXX_STANDARD_REQUIRED ON)
if(TARGET gstnvdsanalytics AND TARGET gstnvmultistream)
    add_dependencies(test_nvdsanalytics_lc_element gstnvdsanalytics gstnvmultistream)
endif()
add_test(NAME nvdsanalytics_lc_element COMMAND test_nvdsanalytics_lc_element)
set_tests_properties(
    nvdsanalytics_lc_element PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                        "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# #317 — display meta (osd-mode / display-font-size / display-obj-cnt) and objCnt.
add_executable(test_nvds_analytics_osd test_nvds_analytics_osd.cpp)
target_link_libraries(test_nvds_analytics_osd PRIVATE nvds_analytics)
target_compile_options(test_nvds_analytics_osd PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvds_analytics_osd PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nvds_analytics_osd COMMAND test_nvds_analytics_osd)

add_executable(test_nvdsanalytics_osd_element test_nvdsanalytics_osd_element.cpp)
target_link_libraries(test_nvdsanalytics_osd_element PRIVATE PkgConfig::ANALYTICS_TEST_GST
                      nvdsgst_meta nvds_meta)
target_compile_definitions(test_nvdsanalytics_osd_element PRIVATE
                           GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_nvdsanalytics_osd_element PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvdsanalytics_osd_element PROPERTIES CXX_STANDARD 17
                      CXX_STANDARD_REQUIRED ON)
if(TARGET gstnvdsanalytics AND TARGET gstnvmultistream)
    add_dependencies(test_nvdsanalytics_osd_element gstnvdsanalytics gstnvmultistream)
endif()
add_test(NAME nvdsanalytics_osd_element COMMAND test_nvdsanalytics_osd_element)
set_tests_properties(
    nvdsanalytics_osd_element PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                         "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
