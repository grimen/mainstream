add_executable(test_nvdsxfer test_nvdsxfer.c)
target_link_libraries(test_nvdsxfer PRIVATE gstelements_nvdsxfer nvbufsurface nvdsgst_meta)
target_compile_options(test_nvdsxfer PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsxfer COMMAND test_nvdsxfer)

add_executable(test_nvdsxfer_contract test_nvdsxfer_contract.c)
target_link_libraries(test_nvdsxfer_contract PRIVATE gstelements_nvdsxfer nvbufsurface nvdsgst_meta)
target_compile_options(test_nvdsxfer_contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsxfer_contract COMMAND test_nvdsxfer_contract)

find_package(PkgConfig REQUIRED)
pkg_check_modules(TEST_XFER_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
add_executable(test_nvdsxfer_plugin test_nvdsxfer_plugin.c)
target_link_libraries(test_nvdsxfer_plugin PRIVATE PkgConfig::TEST_XFER_GST)
target_compile_options(test_nvdsxfer_plugin PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdsxfer_plugin gstnvdsxfer)
add_test(NAME nvdsxfer_plugin COMMAND test_nvdsxfer_plugin "$<TARGET_FILE:gstnvdsxfer>")

find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
find_library(HIP_LIBRARY amdhip64 HINTS /opt/rocm/lib)
if(HIP_INCLUDE_DIR AND HIP_LIBRARY)
    add_executable(test_nvdsxfer_gpu test_nvdsxfer_gpu.c)
    target_link_libraries(test_nvdsxfer_gpu PRIVATE gstelements_nvdsxfer nvbufsurface)
    target_compile_options(test_nvdsxfer_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvdsxfer_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    target_include_directories(test_nvdsxfer_gpu PRIVATE ${HIP_INCLUDE_DIR})
    add_test(NAME nvdsxfer_gpu COMMAND test_nvdsxfer_gpu)
    set_tests_properties(nvdsxfer_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP" TIMEOUT 60)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(test_nvdsxfer_gpu PROPERTIES HIP_ARCHITECTURES
                                                       "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_executable(test_nvdsxfer_faults test_nvdsxfer_faults.c)
target_link_libraries(test_nvdsxfer_faults PRIVATE gstelements_nvdsxfer nvbufsurface dl)
target_compile_options(test_nvdsxfer_faults PRIVATE -Wall -Wextra -Werror
                                                    -Wno-missing-field-initializers)
target_compile_definitions(test_nvdsxfer_faults
                           PRIVATE "XFER_PLUGIN_SO=\"$<TARGET_FILE:gstnvdsxfer>\"")
target_link_options(
    test_nvdsxfer_faults
    PRIVATE
    -Wl,--wrap=NvBufSurfaceCreate
    -Wl,--wrap=gst_video_frame_map
    -Wl,--wrap=gst_buffer_map
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=NvBufSurfaceSyncForDevice)
if(HIP_INCLUDE_DIR AND HIP_LIBRARY)
    target_compile_definitions(test_nvdsxfer_faults PRIVATE MAINSTREAM_TEST_HAVE_HIP=1
                                                            __HIP_PLATFORM_AMD__=1)
    target_include_directories(test_nvdsxfer_faults PRIVATE ${HIP_INCLUDE_DIR})
    target_link_options(
        test_nvdsxfer_faults
        PRIVATE
        -Wl,--wrap=hipGetDeviceCount
        -Wl,--wrap=hipSetDevice
        -Wl,--wrap=hipDeviceCanAccessPeer
        -Wl,--wrap=hipDeviceEnablePeerAccess
        -Wl,--wrap=hipMalloc
        -Wl,--wrap=hipFree
        -Wl,--wrap=hipHostMalloc
        -Wl,--wrap=hipHostFree
        -Wl,--wrap=hipMemcpy
        -Wl,--wrap=hipMemcpyPeer
        -Wl,--wrap=hipDeviceSynchronize
        -Wl,--wrap=NvBufSurfaceMapCudaBuffer
        -Wl,--wrap=NvBufSurfaceUnMapCudaBuffer)
endif()
add_dependencies(test_nvdsxfer_faults gstnvdsxfer)
add_test(NAME nvdsxfer_faults COMMAND test_nvdsxfer_faults)
set_tests_properties(nvdsxfer_faults PROPERTIES TIMEOUT 60)
