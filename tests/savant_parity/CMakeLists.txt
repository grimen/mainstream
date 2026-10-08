# Savant detector object JSON. CPU only. Registered from tests/CMakeLists.txt.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(savant_object_json LANGUAGES NONE)
    enable_testing()
endif()
add_test(NAME savant_object_json COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_normalize.py)
