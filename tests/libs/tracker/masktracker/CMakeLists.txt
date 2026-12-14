add_executable(test_masktracker test_masktracker.cpp)
target_include_directories(
    test_masktracker
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/libs/tracker/masktracker)
target_link_libraries(test_masktracker PRIVATE nvmot_masktracker ${CMAKE_DL_LIBS})
set_target_properties(test_masktracker PROPERTIES CXX_STANDARD 17)
target_compile_options(test_masktracker PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_masktracker
    PRIVATE
        NVMOT_MASKTRACKER_SO="$<TARGET_FILE:nvds_masktracker>"
        MASKTRACKER_CONFIG_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../../../src/libs/tracker/masktracker/config_tracker_MaskTracker.yml"
)
add_dependencies(test_masktracker nvds_masktracker)
add_test(NAME nvmot_masktracker COMMAND test_masktracker)

add_executable(test_masktracker_sam2 test_masktracker_sam2.cpp)
target_include_directories(
    test_masktracker_sam2 PRIVATE ${CMAKE_SOURCE_DIR}/../includes
                                  ${CMAKE_SOURCE_DIR}/libs/tracker/masktracker)
target_link_libraries(test_masktracker_sam2 PRIVATE nvmot_masktracker)
set_target_properties(test_masktracker_sam2 PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
target_compile_options(test_masktracker_sam2 PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_masktracker_sam2
    PRIVATE
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym
    -Wl,--wrap=dladdr
    -Wl,--wrap=realpath
    -Wl,--wrap=g_file_get_contents
    -Wl,--wrap=masktracker_hip_available
    -Wl,--wrap=masktracker_hip_iou)
target_link_libraries(test_masktracker_sam2 PRIVATE ${CMAKE_DL_LIBS})
target_compile_definitions(
    test_masktracker_sam2
    PRIVATE VALID_ONNX="${CMAKE_CURRENT_SOURCE_DIR}/../deepsort/tiny_reid.onnx")
add_test(NAME nvmot_masktracker_sam2 COMMAND test_masktracker_sam2)

add_executable(test_masktracker_gpu test_masktracker_gpu.cpp)
target_include_directories(
    test_masktracker_gpu
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/libs/tracker/masktracker)
target_link_libraries(test_masktracker_gpu PRIVATE nvmot_masktracker)
target_compile_options(test_masktracker_gpu PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_masktracker_gpu PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
if(TARGET nvmot_masktracker_hip)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_masktracker test_masktracker_gpu test_masktracker_sam2
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvmot_masktracker_gpu COMMAND test_masktracker_gpu)
set_tests_properties(nvmot_masktracker_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
option(MAINSTREAM_MASKTRACKER_REQUIRE_HIP "Register required MaskTracker HIP acceptance test" OFF)
if(MAINSTREAM_MASKTRACKER_REQUIRE_HIP)
    add_test(NAME nvmot_masktracker_gpu_required COMMAND test_masktracker_gpu --require-hip)
    set_tests_properties(nvmot_masktracker_gpu_required PROPERTIES LABELS hardware)
endif()
