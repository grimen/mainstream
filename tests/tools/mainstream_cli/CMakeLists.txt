# User CLI contract tests (issue #955)
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME mainstream_cli_unit COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                          ${CMAKE_CURRENT_SOURCE_DIR} -v)
set_tests_properties(mainstream_cli_unit PROPERTIES TIMEOUT 120)
