# libnvocdr_impl.so through the nvdsvideotemplate custom-lib loader, the way
# the stock nvOCDR apps load it (customlib-name in nvocdr_app_config.yml).
if(TARGET nvocdr_impl AND TARGET nvdscustomlib)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(NVOCDR_TEST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 glib-2.0)
    add_executable(test_nvocdr_customlib test_nvocdr_customlib.c)
    target_include_directories(test_nvocdr_customlib PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
    target_link_libraries(test_nvocdr_customlib PRIVATE nvdscustomlib nvdsgst_meta nvds_meta
                                                        PkgConfig::NVOCDR_TEST_GST)
    target_compile_options(test_nvocdr_customlib PRIVATE -Wall -Wextra -Werror)
    set_target_properties(test_nvocdr_customlib PROPERTIES LINKER_LANGUAGE CXX)
    add_dependencies(test_nvocdr_customlib nvocdr_impl)
    add_test(NAME nvocdr_customlib COMMAND test_nvocdr_customlib $<TARGET_FILE:nvocdr_impl>)
endif()
