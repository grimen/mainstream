find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_test(NAME nvidia_sources_nvidia_sources
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_nvidia_sources.py
            --repo ${CMAKE_SOURCE_DIR}/..)
set_tests_properties(nvidia_sources_nvidia_sources PROPERTIES
    TIMEOUT 120
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
