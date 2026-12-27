find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME python_remainder_python_remainder
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_python_remainder.py --repo
                 ${CMAKE_SOURCE_DIR}/.. --build ${CMAKE_BINARY_DIR})
set_tests_properties(python_remainder_python_remainder PROPERTIES LABELS hardware TIMEOUT 600 WORKING_DIRECTORY
                                                           ${CMAKE_SOURCE_DIR}/..)
