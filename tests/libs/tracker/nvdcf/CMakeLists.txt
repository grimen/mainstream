add_executable(test_nvdcf test_nvdcf.cpp)
target_include_directories(test_nvdcf PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes)
target_link_libraries(test_nvdcf PRIVATE nvmot_nvdcf ${CMAKE_DL_LIBS})
set_target_properties(test_nvdcf PROPERTIES CXX_STANDARD 17)
target_compile_options(test_nvdcf PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvdcf
    PRIVATE
        NVMOT_NVDCF_SO="$<TARGET_FILE:nvds_nvdcf>"
        NVDCF_SAMPLE_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/../../../../src/libs/tracker/nvdcf/config_tracker_NvDCF.yml"
)
add_dependencies(test_nvdcf nvds_nvdcf)
add_test(NAME nvmot_nvdcf COMMAND test_nvdcf)

add_executable(test_dcf test_dcf.cpp)
target_include_directories(
    test_dcf PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes
                     ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/libs/tracker/nvdcf)
target_link_libraries(test_dcf PRIVATE nvmot_nvdcf)
set_target_properties(test_dcf PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
target_compile_options(test_dcf PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmot_dcf COMMAND test_dcf)

if(TARGET nvmot_nvdcf_hip)
    add_executable(test_nvdcf_gpu test_nvdcf_gpu.cpp)
    target_include_directories(
        test_nvdcf_gpu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes
                               ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/libs/tracker/nvdcf)
    target_link_libraries(test_nvdcf_gpu PRIVATE nvmot_nvdcf)
    target_compile_definitions(test_nvdcf_gpu PRIVATE __HIP_PLATFORM_AMD__)
    target_compile_options(test_nvdcf_gpu PRIVATE -Wall -Wextra -Werror)
    set_target_properties(test_nvdcf_gpu PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvdcf test_dcf test_nvdcf_gpu
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    add_test(NAME nvmot_nvdcf_gpu COMMAND test_nvdcf_gpu)
    set_tests_properties(nvmot_nvdcf_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
endif()

add_executable(test_nvdcf_sv3dt test_nvdcf_sv3dt.cpp)
target_include_directories(test_nvdcf_sv3dt
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes)
target_link_libraries(test_nvdcf_sv3dt PRIVATE nvmot_nvdcf ${CMAKE_DL_LIBS})
set_target_properties(test_nvdcf_sv3dt PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
target_compile_options(test_nvdcf_sv3dt PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmot_nvdcf_sv3dt COMMAND test_nvdcf_sv3dt)

add_executable(test_sv3dt test_sv3dt.cpp)
target_include_directories(
    test_sv3dt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes
                       ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/libs/tracker/nvdcf)
target_link_libraries(test_sv3dt PRIVATE nvmot_nvdcf ${CMAKE_DL_LIBS})
target_link_options(
    test_sv3dt
    PRIVATE
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym
    -Wl,--wrap=nvdcf_hip_available
    -Wl,--wrap=nvdcf_hip_ptr_is_device
    -Wl,--wrap=nvdcf_hip_d2h
    -Wl,--wrap=nvdcf_hip_crop_gray
    -Wl,--wrap=nvdcf_hip_ncc)
target_compile_definitions(
    test_sv3dt PRIVATE VALID_ONNX="${CMAKE_CURRENT_SOURCE_DIR}/../deepsort/tiny_reid.onnx")
set_target_properties(test_sv3dt PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
target_compile_options(test_sv3dt PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmot_sv3dt COMMAND test_sv3dt)
