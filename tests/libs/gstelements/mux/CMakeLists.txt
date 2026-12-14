add_executable(test_nvstreammux test_nvstreammux.c)
target_link_libraries(test_nvstreammux PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvstreammux
                           PRIVATE "MUX_TEST_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
set_target_properties(test_nvstreammux PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvstreammux COMMAND test_nvstreammux)

# A surface view handed downstream keeps its parent's pool lease until the view retires, so the pool
# cannot hand the parent out while its surface is in use.
add_executable(test_mux_surface_pool test_mux_surface_pool.c)
target_link_libraries(test_mux_surface_pool PRIVATE gstelements_mux nvbufsurface)
target_compile_options(test_mux_surface_pool PRIVATE -Wall -Wextra -Werror -UNDEBUG)
set_target_properties(test_mux_surface_pool PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME mux_surface_pool COMMAND test_mux_surface_pool)
set_tests_properties(mux_surface_pool PROPERTIES TIMEOUT 20)

add_executable(test_nvstreammux_audio test_nvstreammux_audio.c)
target_link_libraries(test_nvstreammux_audio PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_audio PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvstreammux_audio PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvstreammux_audio COMMAND test_nvstreammux_audio)

add_executable(test_nvstreammux_audio_live test_nvstreammux_audio_live.c)
target_link_libraries(test_nvstreammux_audio_live PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_audio_live PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvstreammux_audio_live PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvstreammux_audio_live COMMAND test_nvstreammux_audio_live)
set_tests_properties(nvstreammux_audio_live PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")

if(TARGET gstelements_mux_hip)
    add_executable(test_nvstreammux_gpu test_nvstreammux_gpu.c)
    target_link_libraries(test_nvstreammux_gpu PRIVATE gstelements_mux nvbufsurface)
    target_compile_options(test_nvstreammux_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvstreammux_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvstreammux_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvstreammux_gpu COMMAND test_nvstreammux_gpu)
    set_tests_properties(nvstreammux_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvstreammux test_nvstreammux_gpu test_nvstreammux_audio test_nvstreammux_audio_live
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

# Config-file-path wrapper (every MuxConfigParser key) + batching keys applied.
add_executable(test_nvstreammux_config test_nvstreammux_config.c)
target_link_libraries(test_nvstreammux_config PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_config PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvstreammux_config
                           PRIVATE "MUX_TEST_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
set_target_properties(test_nvstreammux_config PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvstreammux_config COMMAND test_nvstreammux_config)

add_executable(test_nvstreammux_batching test_nvstreammux_batching.c)
target_link_libraries(test_nvstreammux_batching PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_batching PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvstreammux_batching
                           PRIVATE "MUX_TEST_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
set_target_properties(test_nvstreammux_batching PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvstreammux_batching COMMAND test_nvstreammux_batching)
set_tests_properties(nvstreammux_batching PROPERTIES TIMEOUT 60)

# Nvstreamdemux DS 9.1 parity (audio split, per-pad stream-start/caps, update-caps,
# num-surfaces-per-frame, GstMeta + latency meta, flow per stream).
add_executable(test_nvstreamdemux test_nvstreamdemux.c)
target_link_libraries(test_nvstreamdemux PRIVATE gstelements_mux)
target_compile_options(test_nvstreamdemux PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvstreamdemux PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_mux_hip)
    set_target_properties(test_nvstreamdemux PROPERTIES HIP_ARCHITECTURES
                                                        "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvstreamdemux COMMAND test_nvstreamdemux)
set_tests_properties(nvstreamdemux PROPERTIES TIMEOUT 60)

# DS 9.1 audio mux contract (sink_%u audio -> src, audio batch meta, NVMM re-batch).
add_executable(test_nvstreammux_audio_ds test_nvstreammux_audio_ds.c)
target_link_libraries(test_nvstreammux_audio_ds PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_audio_ds PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvstreammux_audio_ds PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvstreammux_audio_ds COMMAND test_nvstreammux_audio_ds)
set_tests_properties(nvstreammux_audio_ds PROPERTIES TIMEOUT 60)

# Multi-source EOS flush + monotonic batch PTS (mux and through demux).
add_executable(test_nvstreammux_multisource test_nvstreammux_multisource.c)
target_link_libraries(test_nvstreammux_multisource PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_multisource PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvstreammux_multisource PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_mux_hip)
    set_target_properties(test_nvstreammux_multisource PROPERTIES HIP_ARCHITECTURES
                                                                  "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvstreammux_multisource COMMAND test_nvstreammux_multisource)
set_tests_properties(nvstreammux_multisource PROPERTIES TIMEOUT 120)

# Sixteen producers against a blocked consumer: the mux may apply backpressure, but every input
# buffer retires, in order, before teardown.
add_executable(test_nvstreammux_retention test_nvstreammux_retention.c)
target_link_libraries(test_nvstreammux_retention PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_retention PRIVATE -Wall -Wextra -Werror -UNDEBUG)
set_target_properties(test_nvstreammux_retention PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvstreammux_retention COMMAND test_nvstreammux_retention)
set_tests_properties(nvstreammux_retention PROPERTIES TIMEOUT 30)

# Adaptive-batching + sync-inputs pacing (early/late, upstream latency, batch PTS) + NTP stamped on
# arrival.
add_executable(test_nvstreammux_adaptive_sync test_nvstreammux_adaptive_sync.c)
target_link_libraries(test_nvstreammux_adaptive_sync PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_adaptive_sync PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvstreammux_adaptive_sync
                           PRIVATE "MUX_TEST_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
set_target_properties(test_nvstreammux_adaptive_sync PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_mux_hip)
    set_target_properties(test_nvstreammux_adaptive_sync PROPERTIES HIP_ARCHITECTURES
                                                                    "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvstreammux_adaptive_sync COMMAND test_nvstreammux_adaptive_sync)
set_tests_properties(nvstreammux_adaptive_sync PROPERTIES TIMEOUT 120)

# #1000: bounded stream ordering, not a performance assertion.
if(TARGET gstelements_mux_hip AND TARGET gstelements_nvinfer_hip)
    if(NOT CMAKE_HIP_COMPILER AND EXISTS /opt/rocm/lib/llvm/bin/clang++)
        set(CMAKE_HIP_COMPILER /opt/rocm/lib/llvm/bin/clang++)
    endif()
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    enable_language(HIP)
    list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
    find_package(hip REQUIRED)
    set_source_files_properties(stream_wait_kernels.cu PROPERTIES LANGUAGE HIP)
    add_library(test_stream_wait_kernels OBJECT stream_wait_kernels.cu)
    target_link_libraries(test_stream_wait_kernels PRIVATE hip::device)
    target_compile_options(test_stream_wait_kernels PRIVATE -Wall -Wextra -Werror)
    set_target_properties(test_stream_wait_kernels PROPERTIES HIP_ARCHITECTURES
                                                              "${CMAKE_HIP_ARCHITECTURES}")
    add_executable(test_stream_waits test_stream_waits.cpp
                                     $<TARGET_OBJECTS:test_stream_wait_kernels>)
    target_include_directories(
        test_stream_waits PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/mux"
                                  "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer")
    target_link_libraries(test_stream_waits PRIVATE gstelements_mux gstelements_nvinfer hip::host)
    target_compile_options(test_stream_waits PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_stream_waits PRIVATE __HIP_PLATFORM_AMD__=1)
    set_target_properties(
        test_stream_waits
        PROPERTIES CXX_STANDARD 17
                   LINKER_LANGUAGE CXX
                   HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    add_test(NAME stream_waits COMMAND test_stream_waits)
    # The skip exit status holds even when a library printed before the SKIP line.
    set_tests_properties(stream_waits PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP"
                                                 SKIP_RETURN_CODE 77)
endif()

# Failure reporting: injected HIP absence, composition and downstream flow failures end in a bus
# error and a returned flow, never a stalled chain.
add_executable(test_nvstreammux_errors test_nvstreammux_errors.c)
target_link_libraries(test_nvstreammux_errors PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux_errors PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvstreammux_errors PRIVATE -Wl,--wrap=gst_nv_mux_hip_available
                    -Wl,--wrap=gst_nv_mux_blit_frame)
set_target_properties(test_nvstreammux_errors PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_mux_hip)
    set_target_properties(test_nvstreammux_errors PROPERTIES HIP_ARCHITECTURES
                                                             "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvstreammux_errors COMMAND test_nvstreammux_errors)
set_tests_properties(nvstreammux_errors PROPERTIES TIMEOUT 60)

# Host batch blit output lock: digests across scale, padding, formats, methods.
add_executable(test_mux_blit_golden test_mux_blit_golden.c)
target_link_libraries(test_mux_blit_golden PRIVATE gstelements_mux)
target_compile_options(test_mux_blit_golden PRIVATE -Wall -Wextra -Werror)
target_include_directories(test_mux_blit_golden PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(test_mux_blit_golden PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_mux_hip)
    set_target_properties(test_mux_blit_golden PROPERTIES HIP_ARCHITECTURES
                                                          "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME mux_blit_golden COMMAND test_mux_blit_golden)

add_executable(test_nvstreammux_faults test_nvstreammux_faults.c)
target_link_libraries(test_nvstreammux_faults PRIVATE gstelements_mux nvbufsurface dl)
target_include_directories(
    test_nvstreammux_faults
    PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/mux ${CMAKE_SOURCE_DIR}/libs/surface
            ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_nvstreammux_faults PRIVATE -Wall -Wextra -Werror
                                                       -Wno-missing-field-initializers)
target_compile_definitions(test_nvstreammux_faults
                           PRIVATE "MUX_PLUGIN_SO=\"$<TARGET_FILE:gstnvmultistream>\"")
target_link_options(
    test_nvstreammux_faults
    PRIVATE
    -Wl,--wrap=nvds_create_batch_meta
    -Wl,--wrap=gst_buffer_add_nvds_meta
    -Wl,--wrap=nvds_acquire_user_meta_from_pool
    -Wl,--wrap=NvBufSurfaceCreate
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=nvbuf_surface_ref_internal
    -Wl,--wrap=gst_buffer_add_meta
    -Wl,--wrap=gst_memory_new_wrapped
    -Wl,--wrap=gst_buffer_new_wrapped_full
    -Wl,--wrap=gst_buffer_copy_into
    -Wl,--wrap=gst_buffer_add_parent_buffer_meta
    -Wl,--wrap=gst_buffer_new_allocate
    -Wl,--wrap=gst_video_frame_map
    -Wl,--wrap=gst_meta_api_type_register
    -Wl,--wrap=gst_nv_mux_format_to_nvbuf
    -Wl,--wrap=gst_buffer_pool_set_active
    -Wl,--wrap=gst_buffer_map
    -Wl,--wrap=g_get_real_time
    -Wl,--wrap=gst_video_format_to_string
    -Wl,--wrap=gst_nv_mux_hip_available
    -Wl,--wrap=gst_nv_mux_hip_compose_frame
    -Wl,--wrap=gst_nv_mux_hip_compose_frame_async
    -Wl,--wrap=gst_nv_mux_hip_synchronize)
set_target_properties(test_nvstreammux_faults PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_mux_hip)
    set_target_properties(test_nvstreammux_faults PROPERTIES HIP_ARCHITECTURES
                                                             "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvstreammux_faults COMMAND test_nvstreammux_faults)
set_tests_properties(nvstreammux_faults PROPERTIES TIMEOUT 60)
