find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvmultiurisrcbin test_nvmultiurisrcbin.c)
target_link_libraries(test_nvmultiurisrcbin PRIVATE gstelements_multiurisrcbin)
target_compile_options(test_nvmultiurisrcbin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmultiurisrcbin COMMAND test_nvmultiurisrcbin)

add_executable(test_nvmultiurisrcbin_live test_nvmultiurisrcbin_live.c)
target_link_libraries(test_nvmultiurisrcbin_live PRIVATE PkgConfig::GST nvdsgst_meta)
target_compile_options(test_nvmultiurisrcbin_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvmultiurisrcbin_live gstnvmultiurisrcbin gstnvurisrcbin gstnvmultistream
                 gstnvv4l2dec gstnvvideoconvert gstnvv4l2enc)
pkg_check_modules(MS_LIVE_JSONCPP QUIET jsoncpp)
if(MS_LIVE_JSONCPP_FOUND)
    # REST on a running pipeline (nvds_rest_server routes + custom events).
    target_compile_definitions(test_nvmultiurisrcbin_live PRIVATE MS_TEST_NVDS_REST=1)
    target_link_libraries(test_nvmultiurisrcbin_live PRIVATE nvdsgst_customevent)
endif()
add_test(NAME nvmultiurisrcbin_live COMMAND test_nvmultiurisrcbin_live)
set_tests_properties(nvmultiurisrcbin_live PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# DS 9.1 parity: bus messages, source ids, REST rules, error/EOS removal.
add_executable(test_nvmultiurisrcbin_parity test_nvmultiurisrcbin_parity.c)
target_link_libraries(test_nvmultiurisrcbin_parity PRIVATE PkgConfig::GST)
target_compile_options(test_nvmultiurisrcbin_parity PRIVATE -Wall -Wextra -Werror)
pkg_check_modules(MS339_JSONCPP QUIET jsoncpp)
if(MS339_JSONCPP_FOUND)
    # nvmultiurisrcbin serves REST through nvds_rest_server in this configuration.
    target_compile_definitions(test_nvmultiurisrcbin_parity PRIVATE MS_TEST_NVDS_REST=1)
endif()
add_dependencies(test_nvmultiurisrcbin_parity gstnvmultiurisrcbin gstnvurisrcbin gstnvmultistream)
add_test(NAME nvmultiurisrcbin_parity COMMAND test_nvmultiurisrcbin_parity)
set_tests_properties(nvmultiurisrcbin_parity PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# Property contract: read/write of every property, pass-through to the inner
# nvurisrcbin / nvstreammux, comma separated list mapping.
add_executable(test_nvmultiurisrcbin_props test_nvmultiurisrcbin_props.c)
target_link_libraries(test_nvmultiurisrcbin_props PRIVATE PkgConfig::GST)
target_compile_options(test_nvmultiurisrcbin_props PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvmultiurisrcbin_props gstnvmultiurisrcbin gstnvurisrcbin gstnvmultistream)
add_test(NAME nvmultiurisrcbin_props COMMAND test_nvmultiurisrcbin_props)
set_tests_properties(nvmultiurisrcbin_props PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
