add_executable(test_nvvideoconvert test_nvvideoconvert.c)
target_link_libraries(test_nvvideoconvert PRIVATE gstelements_videoconvert)
target_compile_options(test_nvvideoconvert PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvvideoconvert COMMAND test_nvvideoconvert)

# A shallow copy of a pooled output buffer still resolves its device surface.
add_executable(test_converter_parent_surface test_converter_parent_surface.c)
target_link_libraries(test_converter_parent_surface PRIVATE gstelements_videoconvert nvbufsurface)
target_include_directories(test_converter_parent_surface
                           PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../../src/libs/surface")
target_compile_options(test_converter_parent_surface PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME converter_parent_surface COMMAND test_converter_parent_surface)
set_tests_properties(converter_parent_surface PROPERTIES TIMEOUT 30)

# Converter instances own their VA cache and HIP scratch: independent progress, serialized use of
# one instance, scratch retry, concurrent downstream release, and output recycling. Only the
# hardware stages are wrapped.
add_executable(test_converter_isolation test_converter_isolation.c)
target_link_libraries(test_converter_isolation PRIVATE gstelements_videoconvert nvbufsurface)
target_compile_options(test_converter_isolation PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_options(
    test_converter_isolation
    PRIVATE
    -Wl,--wrap=NvBufSurfaceCreate
    -Wl,--wrap=NvBufSurfaceSyncForDevice
    -Wl,--wrap=nvbuf_surface_ref_internal
    -Wl,--wrap=gst_memory_new_wrapped
    -Wl,--wrap=gst_nv_hip_scratch_new
    -Wl,--wrap=gst_nv_hip_scratch_free
    -Wl,--wrap=gst_nv_convert_va_cache_new
    -Wl,--wrap=gst_nv_convert_va_cache_free
    -Wl,--wrap=gst_nv_convert_import_va_buffer_ready
    -Wl,--wrap=gst_nv_convert_va_buffer_to_surface
    -Wl,--wrap=gst_nv_convert_va_ready_hip_scratch
    -Wl,--wrap=gst_nv_convert_surface_hip_scratch
    -Wl,--wrap=gst_nv_convert_frame_hip
    -Wl,--wrap=gst_nv_convert_frame_hip_scratch
    -Wl,--wrap=gst_nv_convert_frame_vpp
    -Wl,--wrap=gst_buffer_pool_set_config)
if(TARGET gstelements_videoconvert_hip)
    set_target_properties(test_converter_isolation PROPERTIES LINKER_LANGUAGE CXX)
endif()
add_test(NAME converter_isolation COMMAND test_converter_isolation)
add_test(NAME converter_scratch_retry COMMAND test_converter_isolation --scratch)
add_test(NAME converter_concurrent_release COMMAND test_converter_isolation --concurrent-release)
add_test(NAME converter_output_pool COMMAND test_converter_isolation --output-pool)
add_test(NAME converter_va_target COMMAND test_converter_isolation --va-target)
# memory:NVMM output memory maps as the NvBufSurface (VA, NVMM and system input), and shallow copies
# keep it and the pooled buffer leased.
add_test(NAME converter_nvmm_descriptor COMMAND test_converter_isolation --descriptor)
add_test(NAME converter_nvmm_descriptor_lease COMMAND test_converter_isolation --descriptor-lease)
set_tests_properties(
    converter_isolation
    converter_scratch_retry
    converter_concurrent_release
    converter_output_pool
    converter_va_target
    converter_nvmm_descriptor
    converter_nvmm_descriptor_lease
    PROPERTIES TIMEOUT 30)

if(TARGET gstelements_videoconvert_hip)
    add_executable(test_converter_stream test_converter_stream.c)
    target_link_libraries(test_converter_stream PRIVATE gstelements_videoconvert nvbufsurface)
    target_compile_options(test_converter_stream PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    target_compile_definitions(test_converter_stream PRIVATE __HIP_PLATFORM_AMD__=1)
    target_link_options(
        test_converter_stream PRIVATE -Wl,--wrap=NvBufSurfaceSyncForDevice
        -Wl,--wrap=hipStreamSynchronize -Wl,--wrap=hipStreamCreateWithFlags
        -Wl,--wrap=hipStreamDestroy)
    add_test(NAME converter_stream COMMAND test_converter_stream)
    add_test(NAME converter_stream_default COMMAND test_converter_stream --default)
    set_tests_properties(converter_stream converter_stream_default
                         PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")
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
        target_link_options(
            test_nvvideoconvert_gpu
            PRIVATE
            -Wl,--wrap=vaCreateConfig
            -Wl,--wrap=vaDestroyConfig
            -Wl,--wrap=vaCreateContext
            -Wl,--wrap=vaDestroyContext
            -Wl,--wrap=vaCreateBuffer
            -Wl,--wrap=vaDestroyBuffer
            -Wl,--wrap=vaRenderPicture
            -Wl,--wrap=vaSyncSurface)
    endif()
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_converter_stream PRIVATE ${HIP_INCLUDE_DIR})
        target_include_directories(test_nvvideoconvert_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvvideoconvert_gpu COMMAND test_nvvideoconvert_gpu)
    set_tests_properties(nvvideoconvert_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
    # Odd-sized NV12/I420 host frames make the host -> device -> host trip whole.
    add_test(NAME nvvideoconvert_gpu_odd_chroma COMMAND test_nvvideoconvert_gpu --odd-chroma)
    set_tests_properties(nvvideoconvert_gpu_odd_chroma PROPERTIES TIMEOUT 60
                                                                  SKIP_REGULAR_EXPRESSION "^SKIP")
    # Separate case: a host without the VA fixture reports a skip instead of a pass.
    add_test(NAME nvvideoconvert_gpu_va_state_lifetime COMMAND test_nvvideoconvert_gpu
                                                               va-state-lifetime)
    set_tests_properties(nvvideoconvert_gpu_va_state_lifetime
                         PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP" SKIP_RETURN_CODE 77)
    # The combined run above cannot report one case as skipped. This entry runs only the VA handoff
    # and exits 77 when it could not be exercised.
    add_test(NAME nvvideoconvert_va_handoff COMMAND test_nvvideoconvert_gpu --va-handoff)
    set_tests_properties(nvvideoconvert_va_handoff PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
endif()

# Host (CPU) contract tests: colour, geometry, caps, NVMM/DMABuf/VA host paths.
# PkgConfig is loaded above only on GPU builds; a CPU-only configure needs it here too.
find_package(PkgConfig REQUIRED)
pkg_check_modules(VCONV_GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
pkg_check_modules(VCONV_GSTALLOC REQUIRED IMPORTED_TARGET gstreamer-allocators-1.0)
add_executable(test_nvvideoconvert_host test_nvvideoconvert_host.c)
target_link_libraries(
    test_nvvideoconvert_host PRIVATE gstelements_videoconvert nvbufsurface
                                     PkgConfig::VCONV_GSTCHECK PkgConfig::VCONV_GSTALLOC m)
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

# Failure reporting: injected conversion and device-allocation failures post a bus error and return
# GST_FLOW_ERROR.
add_executable(test_nvvideoconvert_errors test_nvvideoconvert_errors.c)
target_link_libraries(test_nvvideoconvert_errors PRIVATE gstelements_videoconvert nvbufsurface
                                                         PkgConfig::VCONV_GSTCHECK)
target_compile_options(test_nvvideoconvert_errors PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvvideoconvert_errors
    PRIVATE
    -Wl,--wrap=gst_nv_convert_frame
    -Wl,--wrap=gst_nv_convert_frame_vpp
    -Wl,--wrap=gst_nv_convert_frame_hip
    -Wl,--wrap=gst_nv_convert_frame_hip_scratch
    -Wl,--wrap=gst_nv_convert_va_buffer_vpp
    -Wl,--wrap=NvBufSurfaceCreate)
if(TARGET gstelements_videoconvert_hip)
    set_target_properties(test_nvvideoconvert_errors PROPERTIES LINKER_LANGUAGE CXX)
endif()
add_test(NAME nvvideoconvert_errors COMMAND test_nvvideoconvert_errors)
set_tests_properties(nvvideoconvert_errors PROPERTIES TIMEOUT 60)

add_executable(test_nvvideoconvert_faults test_nvvideoconvert_faults.c)
target_link_libraries(test_nvvideoconvert_faults PRIVATE gstelements_videoconvert nvbufsurface dl)
target_include_directories(test_nvvideoconvert_faults
                           PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../../src/libs/surface")
target_compile_options(test_nvvideoconvert_faults PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvvideoconvert_faults
    PRIVATE VIDEOCONVERT_PLUGIN_SO="${CMAKE_BINARY_DIR}/gst-plugins/gstnvvideoconvert.so")
target_link_options(
    test_nvvideoconvert_faults
    PRIVATE
    -Wl,--wrap=gst_buffer_map
    -Wl,--wrap=gst_video_frame_map
    -Wl,--wrap=gst_video_info_set_format
    -Wl,--wrap=NvBufSurfaceSyncForCpu
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=NvBufSurfaceUnMap
    -Wl,--wrap=NvBufSurfaceSyncForDevice
    -Wl,--wrap=NvBufSurfaceCreate
    -Wl,--wrap=NvBufSurfaceCopy
    -Wl,--wrap=nvbuf_surface_ref_internal
    -Wl,--wrap=NvBufSurfaceImport
    -Wl,--wrap=NvBufSurfaceGetMapParams
    -Wl,--wrap=dup
    -Wl,--wrap=gst_dmabuf_allocator_alloc
    -Wl,--wrap=gst_dmabuf_memory_get_fd
    -Wl,--wrap=gst_buffer_add_video_meta_full
    -Wl,--wrap=gst_nv_convert_va_buffer_vpp
    -Wl,--wrap=gst_nv_convert_va_buffer_to_surface
    -Wl,--wrap=gst_nv_convert_surface_hip_scratch)
pkg_check_modules(VCONV_FAULT_VA QUIET IMPORTED_TARGET libva libva-drm gstreamer-va-1.0)
if(VCONV_FAULT_VA_FOUND)
    target_link_libraries(test_nvvideoconvert_faults PRIVATE PkgConfig::VCONV_FAULT_VA)
    target_compile_definitions(test_nvvideoconvert_faults PRIVATE MAINSTREAM_TEST_HAVE_VA=1
                                                                  MAINSTREAM_HAVE_VA=1)
    target_link_options(
        test_nvvideoconvert_faults
        PRIVATE
        -Wl,--wrap=nv_va_surface_desc
        -Wl,--wrap=open
        -Wl,--wrap=lseek
        -Wl,--wrap=fstat
        -Wl,--wrap=fcntl
        -Wl,--wrap=vaGetDisplayDRM
        -Wl,--wrap=vaInitialize
        -Wl,--wrap=vaTerminate
        -Wl,--wrap=vaMaxNumEntrypoints
        -Wl,--wrap=vaQueryConfigEntrypoints
        -Wl,--wrap=vaCreateConfig
        -Wl,--wrap=vaDestroyConfig
        -Wl,--wrap=vaCreateContext
        -Wl,--wrap=vaDestroyContext
        -Wl,--wrap=vaCreateBuffer
        -Wl,--wrap=vaDestroyBuffer
        -Wl,--wrap=vaCreateSurfaces
        -Wl,--wrap=vaDestroySurfaces
        -Wl,--wrap=vaMapBuffer
        -Wl,--wrap=vaUnmapBuffer
        -Wl,--wrap=vaBeginPicture
        -Wl,--wrap=vaRenderPicture
        -Wl,--wrap=vaEndPicture
        -Wl,--wrap=vaSyncSurface
        -Wl,--wrap=vaDeriveImage
        -Wl,--wrap=vaDestroyImage
        -Wl,--wrap=vaExportSurfaceHandle
        -Wl,--wrap=gst_va_buffer_get_surface
        -Wl,--wrap=gst_va_buffer_peek_display
        -Wl,--wrap=gst_va_display_get_va_dpy)
endif()
if(TARGET gstelements_videoconvert_hip)
    set_target_properties(test_nvvideoconvert_faults PROPERTIES LINKER_LANGUAGE CXX)
endif()
add_dependencies(test_nvvideoconvert_faults gstnvvideoconvert)
add_test(NAME nvvideoconvert_faults COMMAND test_nvvideoconvert_faults)
set_tests_properties(nvvideoconvert_faults PROPERTIES TIMEOUT 60)
