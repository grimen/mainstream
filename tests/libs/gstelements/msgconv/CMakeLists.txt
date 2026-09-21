find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_gst_nvmsgconv test_gst_nvmsgconv.c)
target_link_libraries(test_gst_nvmsgconv PRIVATE PkgConfig::GST)
target_include_directories(test_gst_nvmsgconv PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_gst_nvmsgconv PRIVATE
                           GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvmsgconv PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgconv gstnvmsgconv)
add_test(NAME gst_nvmsgconv COMMAND test_gst_nvmsgconv)
set_tests_properties(gst_nvmsgconv PROPERTIES ENVIRONMENT
                     "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
add_executable(test_gst_nvmsgconv_payload test_gst_nvmsgconv_payload.c)
target_link_libraries(test_gst_nvmsgconv_payload PRIVATE PkgConfig::GST nvdsgst_meta)
target_include_directories(test_gst_nvmsgconv_payload PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_gst_nvmsgconv_payload PRIVATE
                           GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvmsgconv_payload PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgconv_payload gstnvmsgconv)
add_test(NAME gst_nvmsgconv_payload COMMAND test_gst_nvmsgconv_payload)
set_tests_properties(gst_nvmsgconv_payload PROPERTIES ENVIRONMENT
                     "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
