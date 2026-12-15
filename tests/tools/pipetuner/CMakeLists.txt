# AMD/portable PipeTuner pipeline parameter tuning contract tests
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME pipetuner_unit COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                     ${CMAKE_CURRENT_SOURCE_DIR} -v)
set_tests_properties(pipetuner_unit PROPERTIES TIMEOUT 60)
