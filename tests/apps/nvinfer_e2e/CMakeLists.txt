# nvinfer e2e — deepstream-test1 shape with real nvinfer (issue #81)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0)
get_filename_component(NVINFER_E2E_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_nvinfer_e2e test_nvinfer_e2e.c)
target_link_libraries(test_nvinfer_e2e PRIVATE PkgConfig::GSTAPP nvdsgst_meta nvds_meta
                      gstelements_nvinfer ${CMAKE_DL_LIBS})
target_include_directories(test_nvinfer_e2e PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_nvinfer_e2e PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_e2e PRIVATE
                           GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                           "NVINFER_E2E_REPO_ROOT=\"${NVINFER_E2E_REPO_ROOT}\""
                           "NVINFER_E2E_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
add_dependencies(test_nvinfer_e2e gstnvvideoconvert gstnvmultistream gstnvdsosd gstnvv4l2enc
                 gstnvinfer)
add_test(NAME nvinfer_e2e_dummy COMMAND test_nvinfer_e2e dummy)
set_tests_properties(nvinfer_e2e_dummy PROPERTIES TIMEOUT 60)
add_test(NAME nvinfer_e2e_yolo COMMAND test_nvinfer_e2e yolo)
set_tests_properties(nvinfer_e2e_yolo PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")
