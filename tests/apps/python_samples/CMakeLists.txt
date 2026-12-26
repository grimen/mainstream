find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME python_samples_python_samples
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_python_samples.py --repo
                 ${CMAKE_SOURCE_DIR}/.. --build ${CMAKE_BINARY_DIR})
set_tests_properties(python_samples_python_samples PROPERTIES LABELS hardware TIMEOUT 1200 WORKING_DIRECTORY
                                                         ${CMAKE_SOURCE_DIR}/..)
