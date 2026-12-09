cmake_minimum_required(VERSION 3.20)
project(action_tensor_evidence_probe LANGUAGES CXX)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0 gstreamer-app-1.0)

add_library(action_tensor_evidence_probe SHARED probe.cpp)
target_compile_features(action_tensor_evidence_probe PRIVATE cxx_std_17)
target_compile_options(action_tensor_evidence_probe PRIVATE -Wall -Wextra -Werror)
target_include_directories(action_tensor_evidence_probe PRIVATE ../../../includes)
target_link_libraries(action_tensor_evidence_probe PRIVATE PkgConfig::GST ${CMAKE_DL_LIBS})

add_executable(action_tensor_evidence_fixture fixture.cpp)
target_compile_features(action_tensor_evidence_fixture PRIVATE cxx_std_17)
target_compile_options(action_tensor_evidence_fixture PRIVATE -Wall -Wextra -Werror)
target_include_directories(action_tensor_evidence_fixture PRIVATE ../../../includes)
target_link_libraries(action_tensor_evidence_fixture PRIVATE PkgConfig::GST)
target_link_options(action_tensor_evidence_fixture PRIVATE -rdynamic)

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME action_tensor_evidence_cpu_contract COMMAND ${Python3_EXECUTABLE} -m unittest discover
         -s ${CMAKE_CURRENT_SOURCE_DIR} -p test_capture.py -v)
set_tests_properties(action_tensor_evidence_cpu_contract PROPERTIES ENVIRONMENT
    "ACTION_TENSOR_EVIDENCE_FIXTURE=$<TARGET_FILE:action_tensor_evidence_fixture>;ACTION_TENSOR_EVIDENCE_PROBE=$<TARGET_FILE:action_tensor_evidence_probe>")
