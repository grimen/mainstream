# Savant detector object JSON. savant_object_json always runs.
# savant_parity_amd runs two captures when SAVANT_PARITY=1 and skips otherwise.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(savant_object_json LANGUAGES NONE)
    enable_testing()
endif()
add_test(NAME savant_object_json COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_normalize.py)
add_test(NAME savant_parity_amd
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_two_run.py --build ${CMAKE_BINARY_DIR})
set_tests_properties(savant_parity_amd PROPERTIES
    SKIP_REGULAR_EXPRESSION "^SKIP"
    TIMEOUT 2400)
add_test(NAME savant_tracker_amd
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_tracker_two_run.py --build ${CMAKE_BINARY_DIR})
set_tests_properties(savant_tracker_amd PROPERTIES
    SKIP_REGULAR_EXPRESSION "^SKIP"
    TIMEOUT 2400)
