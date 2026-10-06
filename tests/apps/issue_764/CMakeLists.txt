find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_library(issue764_v4l2 SHARED v4l2_device.c)
target_link_libraries(issue764_v4l2 PRIVATE ${CMAKE_DL_LIBS})
target_compile_options(issue764_v4l2 PRIVATE -Wall -Wextra -Werror)
set_target_properties(issue764_v4l2 PROPERTIES
    OUTPUT_NAME issue764_v4l2
    PREFIX "lib")
add_test(NAME issue_764_python_samples
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_python_samples.py
            --repo ${CMAKE_SOURCE_DIR}/..
            --build ${CMAKE_BINARY_DIR})
set_tests_properties(issue_764_python_samples PROPERTIES
    TIMEOUT 1200
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
