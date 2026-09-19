get_filename_component(NVINFER_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

add_executable(test_nvinfer test_nvinfer.c)
target_link_libraries(test_nvinfer PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer COMMAND test_nvinfer)

add_executable(test_nvinfer_functional test_nvinfer_functional.c)
target_link_libraries(test_nvinfer_functional PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_functional PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_functional PRIVATE
    "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_functional COMMAND test_nvinfer_functional)
set_tests_properties(nvinfer_functional PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")
