# Coverage ratchet contract (tools/coverage/README.md).
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME coverage_ratchet_unit
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_ratchet.py)
