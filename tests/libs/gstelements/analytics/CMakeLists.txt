find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_gst_nvdsanalytics test_gst_nvdsanalytics.c)
target_link_libraries(test_gst_nvdsanalytics PRIVATE PkgConfig::GST ${CMAKE_DL_LIBS})
target_compile_definitions(test_gst_nvdsanalytics
                           PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvdsanalytics PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvdsanalytics gstnvdsanalytics)
add_test(NAME gst_nvdsanalytics COMMAND test_gst_nvdsanalytics)
set_tests_properties(gst_nvdsanalytics PROPERTIES ENVIRONMENT
                                                  "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
add_test(NAME gst_nvdsanalytics_static COMMAND test_gst_nvdsanalytics static)
set_tests_properties(gst_nvdsanalytics_static PROPERTIES ENVIRONMENT
                                                         "GST_PLUGIN_PATH=;GST_PLUGIN_SYSTEM_PATH=")

add_executable(test_gst_nvdsanalytics_faults test_gst_nvdsanalytics_faults.c)
target_link_libraries(test_gst_nvdsanalytics_faults PRIVATE gstelements_nvdsanalytics)
set_target_properties(test_gst_nvdsanalytics_faults PROPERTIES LINKER_LANGUAGE CXX)
target_compile_options(test_gst_nvdsanalytics_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_gst_nvdsanalytics_faults PRIVATE -Wl,--wrap=nvds_acquire_user_meta_from_pool
    -Wl,--wrap=nvds_acquire_display_meta_from_pool)
add_test(NAME gst_nvdsanalytics_faults COMMAND test_gst_nvdsanalytics_faults)
