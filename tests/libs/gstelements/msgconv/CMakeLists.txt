find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_gst_nvmsgconv test_gst_nvmsgconv.c)
target_link_libraries(test_gst_nvmsgconv PRIVATE PkgConfig::GST)
target_include_directories(test_gst_nvmsgconv PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_gst_nvmsgconv
                           PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvmsgconv PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgconv gstnvmsgconv)
add_test(NAME gst_nvmsgconv COMMAND test_gst_nvmsgconv)
set_tests_properties(gst_nvmsgconv PROPERTIES ENVIRONMENT
                                              "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
add_executable(test_gst_nvmsgconv_payload test_gst_nvmsgconv_payload.c)
target_link_libraries(test_gst_nvmsgconv_payload PRIVATE PkgConfig::GST nvdsgst_meta)
target_include_directories(test_gst_nvmsgconv_payload PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_gst_nvmsgconv_payload
                           PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvmsgconv_payload PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgconv_payload gstnvmsgconv)
add_test(NAME gst_nvmsgconv_payload COMMAND test_gst_nvmsgconv_payload)
set_tests_properties(gst_nvmsgconv_payload
                     PROPERTIES ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# DS 9.1 element behaviour (events, msg2p-newapi/frame-interval, msg2p-lib, multiple-payloads,
# comp-id, debug-payload-dir) against a fixture converter.
pkg_check_modules(GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_library(custom_msg2p MODULE custom_msg2p.c)
target_include_directories(custom_msg2p PRIVATE ${CMAKE_SOURCE_DIR}/../includes
                                                ${CMAKE_SOURCE_DIR}/libs/nvmsgconv)
target_link_libraries(custom_msg2p PRIVATE PkgConfig::GST)
target_compile_options(custom_msg2p PRIVATE -Wall -Wextra -Werror)
set_target_properties(custom_msg2p PROPERTIES PREFIX "")
add_executable(test_gst_nvmsgconv_meta test_gst_nvmsgconv_meta.c)
target_link_libraries(test_gst_nvmsgconv_meta PRIVATE PkgConfig::GSTCHECK nvdsgst_meta)
target_include_directories(test_gst_nvmsgconv_meta PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(
    test_gst_nvmsgconv_meta PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins"
                                    CUSTOM_MSG2P_LIB="$<TARGET_FILE:custom_msg2p>")
target_compile_options(test_gst_nvmsgconv_meta PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgconv_meta gstnvmsgconv custom_msg2p)
add_test(NAME gst_nvmsgconv_meta COMMAND test_gst_nvmsgconv_meta)
set_tests_properties(gst_nvmsgconv_meta
                     PROPERTIES ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_gst_nvmsgconv_faults test_gst_nvmsgconv_faults.c)
target_link_libraries(test_gst_nvmsgconv_faults PRIVATE gstelements_msgconv PkgConfig::GSTCHECK
                                                        nvdsgst_meta ${CMAKE_DL_LIBS})
target_include_directories(
    test_gst_nvmsgconv_faults
    PRIVATE ${CMAKE_SOURCE_DIR}/../includes ${CMAKE_SOURCE_DIR}/libs/nvmsgconv
            ${CMAKE_SOURCE_DIR}/libs/gstelements/msgconv)
target_compile_definitions(
    test_gst_nvmsgconv_faults
    PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvmsgconv>" EMPTY_SO="$<TARGET_FILE:gstnvdsframeselector>"
            CUSTOM_MSG2P_LIB="$<TARGET_FILE:custom_msg2p>")
target_compile_options(test_gst_nvmsgconv_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_gst_nvmsgconv_faults PRIVATE -Wl,--wrap=g_access -Wl,--wrap=fopen
                    -Wl,--wrap=nvds_acquire_user_meta_from_pool -Wl,--wrap=gst_buffer_add_nvds_meta)
add_dependencies(test_gst_nvmsgconv_faults gstnvmsgconv gstnvdsframeselector custom_msg2p)
add_test(NAME gst_nvmsgconv_faults COMMAND test_gst_nvmsgconv_faults)
set_tests_properties(gst_nvmsgconv_faults PROPERTIES TIMEOUT 30)
