find_package(PkgConfig REQUIRED)
pkg_check_modules(GST_APPSINK_TEST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)

add_executable(test_msappsink test_msappsink.c)
target_link_libraries(test_msappsink PRIVATE PkgConfig::GST_APPSINK_TEST ${CMAKE_DL_LIBS})
target_compile_options(test_msappsink PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_msappsink
                           PRIVATE "MSAPPSINK_PLUGIN=\"$<TARGET_FILE:gstmsappsink>\"")
add_dependencies(test_msappsink gstmsappsink)
add_test(NAME msappsink_plugin COMMAND test_msappsink)
add_test(NAME msappsink_plugin_static COMMAND test_msappsink static)
set_tests_properties(
    msappsink_plugin
    PROPERTIES
        TIMEOUT
        60
        ENVIRONMENT
        "GST_PLUGIN_PATH=$<TARGET_FILE_DIR:gstmsappsink>;GST_REGISTRY=${CMAKE_CURRENT_BINARY_DIR}/msappsink_registry.bin"
)
set_tests_properties(
    msappsink_plugin_static
    PROPERTIES
        TIMEOUT 60 ENVIRONMENT
        "GST_PLUGIN_PATH=;GST_REGISTRY=${CMAKE_CURRENT_BINARY_DIR}/msappsink_static_registry.bin")

# Exercises plugin_init failing when appsrc registration is refused.
add_executable(test_msappsink_fault test_msappsink.c
                                    ${CMAKE_SOURCE_DIR}/libs/gstelements/appsink/plugin.c)
target_include_directories(test_msappsink_fault
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/appsink)
target_link_libraries(test_msappsink_fault PRIVATE gstelements_appsink PkgConfig::GST_APPSINK_TEST
                                                   ${CMAKE_DL_LIBS})
target_compile_definitions(
    test_msappsink_fault PRIVATE MSAPPSINK_FAULT_TEST=1
                                 "MSAPPSINK_PLUGIN=\"$<TARGET_FILE:gstmsappsink>\"")
target_compile_options(test_msappsink_fault PRIVATE -Wall -Wextra -Werror)
target_link_options(test_msappsink_fault PRIVATE -Wl,--wrap=gst_element_register)
add_test(NAME msappsink_fault COMMAND test_msappsink_fault)
set_tests_properties(
    msappsink_fault
    PROPERTIES
        TIMEOUT 60 ENVIRONMENT
        "GST_PLUGIN_PATH=;GST_REGISTRY=${CMAKE_CURRENT_BINARY_DIR}/msappsink_fault_registry.bin")
