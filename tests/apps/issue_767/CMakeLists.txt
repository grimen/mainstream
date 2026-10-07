find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME issue_767_cupy
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_cupy_multistream.py
            --repo ${CMAKE_SOURCE_DIR}/..
            --build ${CMAKE_BINARY_DIR}
            --apps ${CMAKE_BINARY_DIR}/deepstream_python_apps)
set_tests_properties(issue_767_cupy PROPERTIES
    TIMEOUT 600
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
