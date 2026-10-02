find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvurisrcbin test_nvurisrcbin.c)
target_link_libraries(test_nvurisrcbin PRIVATE gstelements_urisrcbin)
target_compile_options(test_nvurisrcbin PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvurisrcbin gstnvunixfd)
add_test(NAME nvurisrcbin COMMAND test_nvurisrcbin)
set_tests_properties(nvurisrcbin PROPERTIES
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nvurisrcbin_live test_nvurisrcbin_live.c)
target_link_libraries(test_nvurisrcbin_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvurisrcbin_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvurisrcbin_live gstnvurisrcbin gstnvunixfd gstnvv4l2dec
                 gstnvvideoconvert gstnvv4l2enc)
add_test(NAME nvurisrcbin_live COMMAND test_nvurisrcbin_live)
set_tests_properties(nvurisrcbin_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME nvurisrcbin_ipc COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/test_nvurisrcbin_ipc.py")
set_tests_properties(nvurisrcbin_ipc PROPERTIES TIMEOUT 20
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

pkg_check_modules(GSTVIDEO REQUIRED IMPORTED_TARGET gstreamer-video-1.0)
add_executable(test_nvurisrcbin_loop test_nvurisrcbin_loop.c)
target_link_libraries(test_nvurisrcbin_loop PRIVATE PkgConfig::GST PkgConfig::GSTVIDEO)
target_compile_options(test_nvurisrcbin_loop PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvurisrcbin_loop gstnvurisrcbin gstnvv4l2dec gstnvvideoconvert)
add_test(NAME nvurisrcbin_loop COMMAND test_nvurisrcbin_loop)
set_tests_properties(nvurisrcbin_loop PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
