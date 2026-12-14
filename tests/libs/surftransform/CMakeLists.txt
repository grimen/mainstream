add_executable(test_nvbufsurftransform test_nvbufsurftransform.c)
target_include_directories(test_nvbufsurftransform PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_nvbufsurftransform PRIVATE nvbufsurftransform)
target_compile_options(test_nvbufsurftransform PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvbufsurftransform COMMAND test_nvbufsurftransform)

add_executable(test_scale_convert_contract test_scale_convert_contract.c)
target_include_directories(test_scale_convert_contract PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_scale_convert_contract PRIVATE nvbufsurftransform)
target_compile_options(test_scale_convert_contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME scale_convert_contract COMMAND test_scale_convert_contract)

if(TARGET nvbufsurftransform_hip)
    add_executable(test_nvbufsurftransform_gpu test_nvbufsurftransform_gpu.c)
    target_include_directories(test_nvbufsurftransform_gpu PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
    target_link_libraries(test_nvbufsurftransform_gpu PRIVATE nvbufsurftransform)
    target_compile_options(test_nvbufsurftransform_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvbufsurftransform_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
    find_package(hip QUIET)
    if(hip_FOUND)
        target_link_libraries(test_nvbufsurftransform_gpu PRIVATE hip::host)
        target_include_directories(test_nvbufsurftransform_gpu PRIVATE ${HIP_INCLUDE_DIR}
                                                                       /opt/rocm/include)
    endif()
    add_test(NAME nvbufsurftransform_gpu COMMAND test_nvbufsurftransform_gpu)
    set_tests_properties(nvbufsurftransform_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
endif()

add_executable(test_composite test_composite.c)
target_link_libraries(test_composite PRIVATE nvbufsurftransform)
target_compile_options(test_composite PRIVATE -Wall -Wextra -Werror)
if(TARGET nvbufsurftransform_hip)
    target_compile_definitions(test_composite PRIVATE COMPOSITE_TEST_HIP=1 __HIP_PLATFORM_AMD__=1)
    target_link_libraries(test_composite PRIVATE hip::host)
endif()
add_test(NAME composite_contract COMMAND test_composite)
add_executable(test_multi_composite test_multi_composite.c)
target_link_libraries(test_multi_composite PRIVATE nvbufsurftransform)
target_compile_options(test_multi_composite PRIVATE -Wall -Wextra -Werror)
if(TARGET nvbufsurftransform_hip)
    target_compile_definitions(test_multi_composite PRIVATE MULTI_TEST_HIP=1 __HIP_PLATFORM_AMD__=1)
    target_link_libraries(test_multi_composite PRIVATE hip::host)
endif()
add_test(NAME multi_composite_contract COMMAND test_multi_composite)
# Hardware gate is explicit: test_composite --gpu (failure, never SKIP, without a device).
if(TARGET nvbufsurftransform_hip
   AND UNIX
   AND NOT APPLE)
    add_executable(test_composite_failure test_composite_failure.c)
    target_link_libraries(test_composite_failure PRIVATE nvbufsurftransform)
    target_link_options(test_composite_failure PRIVATE "-Wl,--wrap=nvbst_composite_hip")
    add_test(NAME composite_execution_failure COMMAND test_composite_failure)
    add_executable(test_composite_hip_failure test_composite_hip_failure.c)
    target_compile_definitions(test_composite_hip_failure PRIVATE __HIP_PLATFORM_AMD__=1)
    target_link_libraries(test_composite_hip_failure PRIVATE nvbufsurftransform hip::host)
    target_link_options(
        test_composite_hip_failure PRIVATE "-Wl,--wrap=hipMalloc" "-Wl,--wrap=hipFree"
        "-Wl,--wrap=hipMemcpyAsync" "-Wl,--wrap=hipStreamSynchronize")
endif()

if(TARGET nvbufsurftransform_hip)
    add_test(NAME nvbufsurftransform_host COMMAND test_nvbufsurftransform)
    add_test(NAME scale_convert_contract_host COMMAND test_scale_convert_contract)
    add_test(NAME composite_contract_host COMMAND test_composite)
    add_test(NAME multi_composite_contract_host COMMAND test_multi_composite)
    set_tests_properties(
        nvbufsurftransform_host scale_convert_contract_host composite_contract_host
        multi_composite_contract_host PROPERTIES ENVIRONMENT
                                                 "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")
endif()

option(MAINSTREAM_REQUIRE_COMPOSITE_GPU_TESTS "Register mandatory AMD composite gates" OFF)
if(MAINSTREAM_REQUIRE_COMPOSITE_GPU_TESTS)
    if(NOT TARGET test_composite_hip_failure)
        message(FATAL_ERROR "Composite hardware gates require a Linux HIP build")
    endif()
    add_test(NAME composite_amd COMMAND test_composite --gpu)
    add_test(NAME composite_amd_failures COMMAND test_composite_hip_failure)
    add_test(NAME multi_composite_amd COMMAND test_multi_composite --gpu)
    set_tests_properties(composite_amd composite_amd_failures multi_composite_amd PROPERTIES TIMEOUT
                                                                                             120)
endif()

add_executable(test_nvbufsurftransform_faults test_nvbufsurftransform_faults.c)
target_include_directories(
    test_nvbufsurftransform_faults
    PRIVATE ${CMAKE_SOURCE_DIR}/../includes ${CMAKE_SOURCE_DIR}/libs/surftransform
            ${CMAKE_SOURCE_DIR}/libs/surface)
target_link_libraries(test_nvbufsurftransform_faults PRIVATE nvbufsurftransform nvbufsurface m)
target_compile_options(test_nvbufsurftransform_faults PRIVATE -Wall -Wextra -Werror
                                                              -Wno-missing-field-initializers)
target_link_options(
    test_nvbufsurftransform_faults
    PRIVATE
    -Wl,--wrap=nvbst_hip_available
    -Wl,--wrap=calloc
    -Wl,--wrap=malloc
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=NvBufSurfaceUnMap
    -Wl,--wrap=NvBufSurfaceSyncForDevice
    -Wl,--wrap=poll)
if(TARGET nvbufsurftransform_hip)
    target_compile_definitions(test_nvbufsurftransform_faults PRIVATE MAINSTREAM_TEST_HAVE_HIP=1)
    target_link_options(
        test_nvbufsurftransform_faults PRIVATE -Wl,--wrap=nvbst_hip_device_valid
        -Wl,--wrap=nvbst_hip_run -Wl,--wrap=nvbst_hip_run_blend -Wl,--wrap=nvbst_hip_run_contract)
endif()
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(ST_FAULT_VA QUIET libva libva-drm)
    pkg_check_modules(ST_FAULT_DRM QUIET libdrm)
endif()
find_path(ST_FAULT_HIP_INC hip/hip_runtime_api.h HINTS /opt/rocm/include)
if(MAINSTREAM_SURFACE_ENABLE_VA
   AND MAINSTREAM_SURFACE_ENABLE_HIP
   AND ST_FAULT_VA_FOUND
   AND ST_FAULT_DRM_FOUND
   AND ST_FAULT_HIP_INC
   AND HIP_LIBRARY)
    target_compile_definitions(test_nvbufsurftransform_faults PRIVATE MAINSTREAM_TEST_HAVE_VA=1
                                                                      MAINSTREAM_HAVE_VA=1)
    target_link_options(test_nvbufsurftransform_faults PRIVATE -Wl,--wrap=NvBufSurfaceFromFd
                        -Wl,--wrap=nv_va_surface_hip_acquire)
endif()
add_test(NAME nvbufsurftransform_faults COMMAND test_nvbufsurftransform_faults)
set_tests_properties(nvbufsurftransform_faults PROPERTIES TIMEOUT 60)
