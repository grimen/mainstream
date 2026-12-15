# Inference Builder AMD & MCP Server contract tests
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME inference_builder_unit COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                             ${CMAKE_CURRENT_SOURCE_DIR} -p
                                             test_inference_builder_amd.py -v)
set_tests_properties(inference_builder_unit PROPERTIES TIMEOUT 60)

add_test(NAME inference_builder_mcp_unit COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                                 ${CMAKE_CURRENT_SOURCE_DIR} -p
                                                 test_mcp_server_amd.py -v)
set_tests_properties(inference_builder_mcp_unit PROPERTIES TIMEOUT 60)
