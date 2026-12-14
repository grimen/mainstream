add_executable(test_nvof test_nvof.c)
target_link_libraries(test_nvof PRIVATE gstelements_nvof)
target_compile_options(test_nvof PRIVATE -Wall -Wextra -Werror)
# Fault injection for nvofvisual's NVMM output surface.
target_link_options(test_nvof PRIVATE -Wl,--wrap=NvBufSurfaceCreate -Wl,--wrap=NvBufSurfaceMap
                    -Wl,--wrap=NvBufSurfaceDestroy)
set_target_properties(test_nvof PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvof COMMAND test_nvof)
set_tests_properties(nvof PROPERTIES TIMEOUT 60)

if(TARGET gstelements_nvof_hip)
    add_executable(test_nvof_gpu test_nvof_gpu.c)
    target_link_libraries(test_nvof_gpu PRIVATE gstelements_nvof nvbufsurface)
    target_compile_options(test_nvof_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvof_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvof_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvof_gpu COMMAND test_nvof_gpu)
    set_tests_properties(nvof_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvof test_nvof_gpu PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES
                                                               "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_executable(test_nvof_faults test_nvof_faults.c)
target_link_libraries(test_nvof_faults PRIVATE gstelements_nvof nvbufsurface ${CMAKE_DL_LIBS})
target_include_directories(test_nvof_faults PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/nvof
                                                    ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_nvof_faults PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvof>")
target_compile_options(test_nvof_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvof_faults
    PRIVATE
    -Wl,--wrap=gst_nv_of_hip_available
    -Wl,--wrap=malloc
    -Wl,--wrap=g_malloc
    -Wl,--wrap=fopen
    -Wl,--wrap=gst_buffer_map
    -Wl,--wrap=gst_video_frame_map
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=gst_buffer_remove_meta
    -Wl,--wrap=nvds_acquire_user_meta_from_pool
    -Wl,--wrap=gst_buffer_add_nvds_meta)
set_target_properties(test_nvof_faults PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_nvof_hip)
    set_target_properties(test_nvof_faults PROPERTIES HIP_ARCHITECTURES
                                                      "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_dependencies(test_nvof_faults gstnvof)
add_test(NAME nvof_faults COMMAND test_nvof_faults)
set_tests_properties(nvof_faults PROPERTIES TIMEOUT 60)
