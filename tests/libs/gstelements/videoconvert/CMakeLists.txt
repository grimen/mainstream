add_executable(test_nvvideoconvert test_nvvideoconvert.c)
target_link_libraries(test_nvvideoconvert PRIVATE gstelements_videoconvert)
target_compile_options(test_nvvideoconvert PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvvideoconvert COMMAND test_nvvideoconvert)

if(TARGET gstelements_videoconvert_hip)
    add_executable(test_converter_stream test_converter_stream.c)
    target_link_libraries(test_converter_stream PRIVATE gstelements_videoconvert nvbufsurface)
    target_compile_options(test_converter_stream PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    target_compile_definitions(test_converter_stream PRIVATE __HIP_PLATFORM_AMD__=1)
    target_link_options(test_converter_stream PRIVATE -Wl,--wrap=NvBufSurfaceSyncForDevice
        -Wl,--wrap=hipStreamSynchronize -Wl,--wrap=hipStreamCreateWithFlags -Wl,--wrap=hipStreamDestroy)
    add_test(NAME converter_stream COMMAND test_converter_stream)
    add_test(NAME converter_stream_default COMMAND test_converter_stream --default)
    set_tests_properties(converter_stream converter_stream_default PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")
    add_executable(test_nvvideoconvert_gpu test_nvvideoconvert_gpu.c)
    target_link_libraries(test_nvvideoconvert_gpu PRIVATE gstelements_videoconvert nvbufsurface)
    target_compile_options(test_nvvideoconvert_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvvideoconvert_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GSTALLOC REQUIRED IMPORTED_TARGET gstreamer-allocators-1.0)
    target_link_libraries(test_nvvideoconvert_gpu PRIVATE PkgConfig::GSTALLOC)
    pkg_check_modules(VATEST QUIET IMPORTED_TARGET libva libva-drm gstreamer-va-1.0)
    if(VATEST_FOUND)
        target_link_libraries(test_nvvideoconvert_gpu PRIVATE PkgConfig::VATEST)
        target_compile_definitions(test_nvvideoconvert_gpu PRIVATE MAINSTREAM_TEST_VA_LIFECYCLE=1)
        target_link_options(test_nvvideoconvert_gpu PRIVATE
            -Wl,--wrap=vaCreateConfig -Wl,--wrap=vaDestroyConfig
            -Wl,--wrap=vaCreateContext -Wl,--wrap=vaDestroyContext
            -Wl,--wrap=vaCreateBuffer -Wl,--wrap=vaDestroyBuffer
            -Wl,--wrap=vaRenderPicture -Wl,--wrap=vaSyncSurface)
    endif()
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_converter_stream PRIVATE ${HIP_INCLUDE_DIR})
        target_include_directories(test_nvvideoconvert_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvvideoconvert_gpu COMMAND test_nvvideoconvert_gpu)
    set_tests_properties(nvvideoconvert_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
    # Separate case: a host without the VA fixture reports a skip instead of a pass.
    add_test(NAME nvvideoconvert_gpu_va_state_lifetime
             COMMAND test_nvvideoconvert_gpu va-state-lifetime)
    set_tests_properties(nvvideoconvert_gpu_va_state_lifetime
                         PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP" SKIP_RETURN_CODE 77)
    # The combined run above cannot report one case as skipped. This entry runs
    # only the VA handoff and exits 77 when it could not be exercised.
    add_test(NAME nvvideoconvert_va_handoff COMMAND test_nvvideoconvert_gpu --va-handoff)
    set_tests_properties(nvvideoconvert_va_handoff PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
endif()

# Host (CPU) contract tests: colour, geometry, caps, NVMM/DMABuf/VA host paths.
pkg_check_modules(VCONV_GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
pkg_check_modules(VCONV_GSTALLOC REQUIRED IMPORTED_TARGET gstreamer-allocators-1.0)
add_executable(test_nvvideoconvert_host test_nvvideoconvert_host.c)
target_link_libraries(test_nvvideoconvert_host PRIVATE gstelements_videoconvert nvbufsurface
                                                       PkgConfig::VCONV_GSTCHECK
                                                       PkgConfig::VCONV_GSTALLOC m)
target_compile_options(test_nvvideoconvert_host PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvvideoconvert_host COMMAND test_nvvideoconvert_host)
set_tests_properties(nvvideoconvert_host PROPERTIES TIMEOUT 60)

# The loadable plugin module, as gst-inspect / GST_PLUGIN_PATH users see it.
add_executable(test_nvvideoconvert_plugin test_nvvideoconvert_plugin.c)
target_link_libraries(test_nvvideoconvert_plugin PRIVATE PkgConfig::VCONV_GSTCHECK)
target_compile_options(test_nvvideoconvert_plugin PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvvideoconvert_plugin
                           PRIVATE NVVIDEOCONVERT_PLUGIN="$<TARGET_FILE:gstnvvideoconvert>")
add_dependencies(test_nvvideoconvert_plugin gstnvvideoconvert)
add_test(NAME nvvideoconvert_plugin COMMAND test_nvvideoconvert_plugin)

# Failure reporting: injected conversion and device-allocation failures post a
# bus error and return GST_FLOW_ERROR.
add_executable(test_nvvideoconvert_errors test_nvvideoconvert_errors.c)
target_link_libraries(test_nvvideoconvert_errors PRIVATE gstelements_videoconvert nvbufsurface
                                                         PkgConfig::VCONV_GSTCHECK)
target_compile_options(test_nvvideoconvert_errors PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvvideoconvert_errors PRIVATE
    -Wl,--wrap=gst_nv_convert_frame -Wl,--wrap=gst_nv_convert_frame_vpp
    -Wl,--wrap=gst_nv_convert_frame_hip -Wl,--wrap=gst_nv_convert_frame_hip_scratch
    -Wl,--wrap=gst_nv_convert_va_buffer_vpp -Wl,--wrap=NvBufSurfaceCreate)
if(TARGET gstelements_videoconvert_hip)
    set_target_properties(test_nvvideoconvert_errors PROPERTIES LINKER_LANGUAGE CXX)
endif()
add_test(NAME nvvideoconvert_errors COMMAND test_nvvideoconvert_errors)
set_tests_properties(nvvideoconvert_errors PROPERTIES TIMEOUT 60)
