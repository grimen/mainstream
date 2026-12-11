# T3 linker oracle and T4 boundary guard contract tests. The repository
# cases run the oracle and the guard on this build tree.
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME boundary_tools_contract
         COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR} -v)
set_tests_properties(boundary_tools_contract PROPERTIES TIMEOUT 120 ENVIRONMENT
                                                        "MAINSTREAM_BUILD_DIR=${CMAKE_BINARY_DIR}")
