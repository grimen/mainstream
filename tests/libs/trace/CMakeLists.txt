# SPDX-License-Identifier: Apache-2.0
# The contract test compiles the recorder and its fixtures itself, so it runs in every build,
# not only when MAINSTREAM_TRACE_FUNCTIONS is ON.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME function_trace_contract
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_trace.py)
set_tests_properties(function_trace_contract PROPERTIES TIMEOUT 120)
