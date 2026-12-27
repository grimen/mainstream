find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME platform_info_platform_info
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_platform_info.py
            --repo ${CMAKE_SOURCE_DIR}/..
            --build ${CMAKE_BINARY_DIR})
set_tests_properties(platform_info_platform_info PROPERTIES
    LABELS hardware
    TIMEOUT 120
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
