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

# Stand-in nvstreammux / nvurisrcbin factories: source-id allocation, link and
# request failures, retry after a failed NULL->READY, removal races.
add_executable(test_nvmultiurisrcbin_standin test_nvmultiurisrcbin_standin.c)
target_link_libraries(test_nvmultiurisrcbin_standin PRIVATE gstelements_multiurisrcbin)
target_compile_options(test_nvmultiurisrcbin_standin PRIVATE -Wall -Wextra -Werror)
# One GST_ITERATOR_RESYNC on request, as a concurrent child change produces.
target_link_options(test_nvmultiurisrcbin_standin PRIVATE -Wl,--wrap=gst_iterator_next)
add_dependencies(test_nvmultiurisrcbin_standin gstnvmultiurisrcbin)
add_test(NAME nvmultiurisrcbin_standin COMMAND test_nvmultiurisrcbin_standin)
set_tests_properties(nvmultiurisrcbin_standin PROPERTIES TIMEOUT 60)
add_test(NAME nvmultiurisrcbin_plugin_static
         COMMAND test_nvmultiurisrcbin_standin --static $<TARGET_FILE:gstnvmultiurisrcbin>)

# nvds_rest_server callbacks fed request structs directly (start/stop wrapped).
if(TARGET nvds_rest_server)
    add_executable(test_nvmultiurisrcbin_rest_cb test_nvmultiurisrcbin_rest_cb.cpp)
    target_link_libraries(test_nvmultiurisrcbin_rest_cb PRIVATE gstelements_multiurisrcbin
                                                                nvds_rest_server nvdsgst_customevent)
    set_target_properties(test_nvmultiurisrcbin_rest_cb PROPERTIES CXX_STANDARD 17
                          CXX_STANDARD_REQUIRED ON)
    target_compile_options(test_nvmultiurisrcbin_rest_cb PRIVATE -Wall -Wextra -Werror)
    target_link_options(
        test_nvmultiurisrcbin_rest_cb PRIVATE
        -Wl,--wrap=_Z22nvds_rest_server_startP16NvDsServerConfigP19NvDsServerCallbacksPv
        -Wl,--wrap=_Z21nvds_rest_server_stopP14NvDsRestServer
        -Wl,--wrap=gst_nvevent_analytics_reload_config_update)
    add_test(NAME nvmultiurisrcbin_rest_cb COMMAND test_nvmultiurisrcbin_rest_cb)
endif()
