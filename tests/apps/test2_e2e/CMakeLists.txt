# test2 e2e — deepstream-test2 shape with nvinfer + nvtracker (issue #83)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0)
get_filename_component(TEST2_E2E_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_test2_e2e test_test2_e2e.c)
target_link_libraries(test_test2_e2e PRIVATE PkgConfig::GSTAPP nvdsgst_meta nvds_meta
                      gstelements_nvinfer ${CMAKE_DL_LIBS})
target_include_directories(test_test2_e2e PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_test2_e2e PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_test2_e2e PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                           "TEST2_E2E_REPO_ROOT=\"${TEST2_E2E_REPO_ROOT}\""
                           "TEST2_E2E_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
add_dependencies(test_test2_e2e gstnvvideoconvert gstnvmultistream gstnvdsosd gstnvv4l2enc
                 gstnvinfer gstnvtracker)
add_test(NAME test2_e2e_dummy COMMAND test_test2_e2e dummy)
set_tests_properties(test2_e2e_dummy PROPERTIES TIMEOUT 60)
add_test(NAME test2_e2e_yolo COMMAND test_test2_e2e yolo)
set_tests_properties(test2_e2e_yolo PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")
