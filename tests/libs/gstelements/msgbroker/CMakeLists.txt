find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_gst_nvmsgbroker test_gst_nvmsgbroker.c)
target_link_libraries(test_gst_nvmsgbroker PRIVATE PkgConfig::GST)
target_compile_definitions(test_gst_nvmsgbroker
                           PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvmsgbroker PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgbroker gstnvmsgbroker)
add_test(NAME gst_nvmsgbroker COMMAND test_gst_nvmsgbroker)
set_tests_properties(gst_nvmsgbroker PROPERTIES ENVIRONMENT
                                                "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
add_executable(test_gst_nvmsgbroker_payload test_gst_nvmsgbroker_payload.c)
target_link_libraries(test_gst_nvmsgbroker_payload PRIVATE PkgConfig::GST nvdsgst_meta)
target_include_directories(test_gst_nvmsgbroker_payload PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_gst_nvmsgbroker_payload
                           PRIVATE GST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/gst-plugins")
target_compile_options(test_gst_nvmsgbroker_payload PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_gst_nvmsgbroker_payload gstnvmsgbroker)
add_test(NAME gst_nvmsgbroker_payload COMMAND test_gst_nvmsgbroker_payload)
set_tests_properties(gst_nvmsgbroker_payload
                     PROPERTIES ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_gst_nvmsgbroker_faults test_gst_nvmsgbroker_faults.c)
target_link_libraries(test_gst_nvmsgbroker_faults PRIVATE gstelements_msgbroker PkgConfig::GST
                                                          ${CMAKE_DL_LIBS})
target_include_directories(
    test_gst_nvmsgbroker_faults PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/msgbroker
                                        ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_gst_nvmsgbroker_faults
                           PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvmsgbroker>")
target_compile_options(test_gst_nvmsgbroker_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_gst_nvmsgbroker_faults PRIVATE -Wl,--wrap=nvds_msgapi_send)
add_dependencies(test_gst_nvmsgbroker_faults gstnvmsgbroker)
add_test(NAME gst_nvmsgbroker_faults COMMAND test_gst_nvmsgbroker_faults)
