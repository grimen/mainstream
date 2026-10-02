cmake_minimum_required(VERSION 3.20)
project(issue_651_probe LANGUAGES CXX)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0 gstreamer-app-1.0)

add_library(issue_651_probe SHARED probe.cpp)
target_compile_features(issue_651_probe PRIVATE cxx_std_17)
target_compile_options(issue_651_probe PRIVATE -Wall -Wextra -Werror)
target_include_directories(issue_651_probe PRIVATE ../../../includes)
target_link_libraries(issue_651_probe PRIVATE PkgConfig::GST ${CMAKE_DL_LIBS})

add_executable(issue_651_fixture fixture.cpp)
target_compile_features(issue_651_fixture PRIVATE cxx_std_17)
target_compile_options(issue_651_fixture PRIVATE -Wall -Wextra -Werror)
target_include_directories(issue_651_fixture PRIVATE ../../../includes)
target_link_libraries(issue_651_fixture PRIVATE PkgConfig::GST)
target_link_options(issue_651_fixture PRIVATE -rdynamic)

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_651_cpu_contract COMMAND ${Python3_EXECUTABLE} -m unittest discover
         -s ${CMAKE_CURRENT_SOURCE_DIR} -p test_capture.py -v)
set_tests_properties(issue_651_cpu_contract PROPERTIES ENVIRONMENT
    "ISSUE_651_FIXTURE=$<TARGET_FILE:issue_651_fixture>;ISSUE_651_PROBE=$<TARGET_FILE:issue_651_probe>")
