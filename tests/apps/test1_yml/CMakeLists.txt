find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(TEST1_YML_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_test1_yml test_test1_yml.c)
target_link_libraries(test_test1_yml PRIVATE PkgConfig::GST nvds_yml_parser ${CMAKE_DL_LIBS})
target_include_directories(test_test1_yml PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_test1_yml PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_test1_yml PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                           "TEST1_YML_REPO_ROOT=\"${TEST1_YML_REPO_ROOT}\"")
set_target_properties(test_test1_yml PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_test1_yml gstnvvideoconvert gstnvmultistream gstnvinfer gstnvdsosd)
add_test(NAME test1_yml_dummy COMMAND test_test1_yml dummy)
set_tests_properties(test1_yml_dummy PROPERTIES TIMEOUT 60 ENVIRONMENT
                     "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
add_test(NAME test1_yml_yolo COMMAND test_test1_yml yolo)
set_tests_properties(
    test1_yml_yolo PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                              "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
