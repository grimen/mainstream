# DeepStream Coding Agent skills & AMD workflow contract tests
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME deepstream_coding_agent COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                              ${CMAKE_CURRENT_SOURCE_DIR} -v)
set_tests_properties(deepstream_coding_agent PROPERTIES TIMEOUT 120)
