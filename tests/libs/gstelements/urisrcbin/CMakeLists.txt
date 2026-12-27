find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvurisrcbin test_nvurisrcbin.c)
target_link_libraries(test_nvurisrcbin PRIVATE gstelements_urisrcbin)
target_compile_options(test_nvurisrcbin PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvurisrcbin gstnvunixfd)
add_test(NAME nvurisrcbin COMMAND test_nvurisrcbin)
set_tests_properties(nvurisrcbin PROPERTIES ENVIRONMENT
                                            "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nvurisrcbin_live test_nvurisrcbin_live.c)
target_link_libraries(test_nvurisrcbin_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvurisrcbin_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvurisrcbin_live gstnvurisrcbin gstnvunixfd gstnvv4l2dec gstnvvideoconvert
                 gstnvv4l2enc)
add_test(NAME nvurisrcbin_live COMMAND test_nvurisrcbin_live)
set_tests_properties(
    nvurisrcbin_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME nvurisrcbin_ipc COMMAND "${Python3_EXECUTABLE}"
                                      "${CMAKE_CURRENT_SOURCE_DIR}/test_nvurisrcbin_ipc.py")
set_tests_properties(nvurisrcbin_ipc PROPERTIES TIMEOUT 20 ENVIRONMENT
                                                "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

pkg_check_modules(GSTVIDEO REQUIRED IMPORTED_TARGET gstreamer-video-1.0)
add_executable(test_nvurisrcbin_loop test_nvurisrcbin_loop.c)
target_link_libraries(test_nvurisrcbin_loop PRIVATE PkgConfig::GST PkgConfig::GSTVIDEO)
target_compile_options(test_nvurisrcbin_loop PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvurisrcbin_loop gstnvurisrcbin gstnvv4l2dec gstnvvideoconvert)
add_test(NAME nvurisrcbin_loop COMMAND test_nvurisrcbin_loop)
set_tests_properties(
    nvurisrcbin_loop PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

pkg_check_modules(FILEEOS_ALLOC REQUIRED IMPORTED_TARGET gstreamer-allocators-1.0)
add_executable(test_nvurisrcbin_file_eos test_nvurisrcbin_file_eos.c)
target_link_libraries(test_nvurisrcbin_file_eos PRIVATE PkgConfig::GST PkgConfig::FILEEOS_ALLOC)
target_compile_options(test_nvurisrcbin_file_eos PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvurisrcbin_file_eos
                           PRIVATE MAINSTREAM_REPO_ROOT="${CMAKE_SOURCE_DIR}/..")
add_dependencies(test_nvurisrcbin_file_eos gstnvurisrcbin gstnvv4l2dec gstnvvideoconvert)
add_test(NAME nvurisrcbin_file_eos COMMAND test_nvurisrcbin_file_eos)
set_tests_properties(
    nvurisrcbin_file_eos PROPERTIES TIMEOUT 60 LABELS hardware ENVIRONMENT
                                    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nvurisrcbin_faults test_nvurisrcbin_faults.c)
target_link_libraries(test_nvurisrcbin_faults PRIVATE gstelements_urisrcbin dl)
target_compile_options(test_nvurisrcbin_faults PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvurisrcbin_faults
    PRIVATE URISRCBIN_PLUGIN_SO="${CMAKE_BINARY_DIR}/gst-plugins/gstnvurisrcbin.so")
target_link_options(
    test_nvurisrcbin_faults
    PRIVATE
    -Wl,--wrap=gst_element_factory_find
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_element_get_static_pad
    -Wl,--wrap=gst_ghost_pad_new_from_template
    -Wl,--wrap=gst_element_link
    -Wl,--wrap=gst_pad_link
    -Wl,--wrap=gst_caps_from_string
    -Wl,--wrap=gst_caps_is_empty
    -Wl,--wrap=gst_pad_push_event
    -Wl,--wrap=gst_iterator_next
    -Wl,--wrap=gst_element_call_async
    -Wl,--wrap=NvDsSRCreate
    -Wl,--wrap=NvDsSRStart
    -Wl,--wrap=NvDsSRStop)
add_dependencies(test_nvurisrcbin_faults gstnvurisrcbin gstnvunixfd gstnvv4l2dec gstnvvideoconvert)
add_test(NAME nvurisrcbin_faults COMMAND test_nvurisrcbin_faults)
set_tests_properties(
    nvurisrcbin_faults PROPERTIES TIMEOUT 60 ENVIRONMENT
                                  "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
