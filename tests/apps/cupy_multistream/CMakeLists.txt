find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME cupy_multistream_cupy
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_cupy_multistream.py --repo
                 ${CMAKE_SOURCE_DIR}/.. --build ${CMAKE_BINARY_DIR})
set_tests_properties(cupy_multistream_cupy PROPERTIES LABELS hardware TIMEOUT 600 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
