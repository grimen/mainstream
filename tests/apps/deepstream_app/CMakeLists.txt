# deepstream-app / test5-shaped YAML e2e (issue #208)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_deepstream_app test_deepstream_app.c)
target_link_libraries(test_deepstream_app PRIVATE mainstream_app PkgConfig::GST ${CMAKE_DL_LIBS})
target_include_directories(test_deepstream_app PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_deepstream_app PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_deepstream_app PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                           "DEEPSTREAM_APP_BIN=\"$<TARGET_FILE:deepstream-app>\"")
set_target_properties(test_deepstream_app PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_deepstream_app deepstream-app gstnvvideoconvert gstnvmultistream gstnvinfer
                 gstnvtracker gstnvdsosd gstnvmultistreamtiler gstnvurisrcbin gstnvv4l2dec
                 gstnvv4l2enc)
add_test(NAME deepstream_app_dummy COMMAND test_deepstream_app)
set_tests_properties(deepstream_app_dummy PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
