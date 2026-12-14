add_executable(test_nvds_roi_gather test_nvds_roi_gather.c)
target_link_libraries(test_nvds_roi_gather PRIVATE nvds_roi_gather)
target_compile_options(test_nvds_roi_gather PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_roi_gather COMMAND test_nvds_roi_gather)
set_tests_properties(nvds_roi_gather PROPERTIES ENVIRONMENT
                                                "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")

add_executable(test_nvds_roi_gather_faults test_nvds_roi_gather_faults.c)
target_link_libraries(test_nvds_roi_gather_faults PRIVATE nvds_roi_gather)
target_compile_options(test_nvds_roi_gather_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvds_roi_gather_faults PRIVATE -Wl,--wrap=NvBufSurfaceMap
                    -Wl,--wrap=NvBufSurfaceUnMap)
add_test(NAME nvds_roi_gather_faults COMMAND test_nvds_roi_gather_faults)
set_tests_properties(nvds_roi_gather_faults PROPERTIES ENVIRONMENT
                                                       "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")

if(TARGET nvds_roi_gather_hip)
    add_executable(test_nvds_roi_gather_gpu test_nvds_roi_gather_gpu.c)
    target_link_libraries(test_nvds_roi_gather_gpu PRIVATE nvds_roi_gather)
    target_compile_options(test_nvds_roi_gather_gpu PRIVATE -Wall -Wextra -Werror)
    target_link_options(test_nvds_roi_gather_gpu PRIVATE -Wl,--wrap=NvBufSurfaceMap)
    target_compile_definitions(test_nvds_roi_gather_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvds_roi_gather_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvds_roi_gather_gpu COMMAND test_nvds_roi_gather_gpu)
    set_tests_properties(nvds_roi_gather_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
endif()
