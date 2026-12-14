if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(deepsort_fixture_cpu CXX)
    enable_testing()
endif()
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME deepsort_fixture_cpu COMMAND ${Python3_EXECUTABLE} -B
                                           ${CMAKE_CURRENT_SOURCE_DIR}/test_reid_fixture.py)
set_tests_properties(deepsort_fixture_cpu PROPERTIES SKIP_RETURN_CODE 77)
add_executable(test_reid_clip test_reid_clip.cpp)
target_compile_features(test_reid_clip PRIVATE cxx_std_17)
target_include_directories(
    test_reid_clip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
                           ${CMAKE_CURRENT_SOURCE_DIR}/../../../../src/libs/tracker/deepsort)
target_compile_options(test_reid_clip PRIVATE -Wall -Wextra -Werror)
add_test(NAME deepsort_crop_cpu COMMAND test_reid_clip)
add_executable(test_reid_pixels test_reid_pixels.cpp)
target_compile_features(test_reid_pixels PRIVATE cxx_std_17)
target_include_directories(
    test_reid_pixels PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
                             ${CMAKE_CURRENT_SOURCE_DIR}/../../../../src/libs/tracker/deepsort)
target_compile_options(test_reid_pixels PRIVATE -Wall -Wextra -Werror)
add_test(NAME deepsort_pixels_cpu COMMAND test_reid_pixels)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    return()
endif()

add_executable(test_deepsort test_deepsort.cpp)
target_include_directories(
    test_deepsort PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
                          ${CMAKE_CURRENT_SOURCE_DIR}/../../../../src/libs/tracker/deepsort)
target_link_libraries(test_deepsort PRIVATE nvmot_deepsort ${CMAKE_DL_LIBS})
set_target_properties(test_deepsort PROPERTIES CXX_STANDARD 17)
target_compile_options(test_deepsort PRIVATE -Wall -Wextra -Werror)
target_link_options(test_deepsort PRIVATE -Wl,--wrap=provider_create -Wl,--wrap=provider_run
                    -Wl,--wrap=provider_outputs_release)
target_compile_definitions(
    test_deepsort PRIVATE NVMOT_DEEPSORT_SO="$<TARGET_FILE:nvds_nvmot_deepsort>"
                          TINY_REID_ONNX="${CMAKE_CURRENT_SOURCE_DIR}/tiny_reid.onnx")
add_dependencies(test_deepsort nvds_nvmot_deepsort)
add_test(NAME nvmot_deepsort COMMAND test_deepsort)

# The same contract run with the MIGraphX ReID model. Without an AMD GPU the provider compiles the
# model for the MIGraphX reference (CPU) target.
add_test(NAME nvmot_deepsort_migraphx COMMAND test_deepsort)
set_tests_properties(nvmot_deepsort_migraphx PROPERTIES ENVIRONMENT MAINSTREAM_TEST_REID_MIGRAPHX=1)
