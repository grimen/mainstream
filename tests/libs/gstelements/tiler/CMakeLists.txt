add_executable(test_nvmultistreamtiler test_nvmultistreamtiler.c)
target_link_libraries(test_nvmultistreamtiler PRIVATE gstelements_tiler nvds_yml_parser)
target_compile_options(test_nvmultistreamtiler PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvmultistreamtiler PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvmultistreamtiler COMMAND test_nvmultistreamtiler)

add_executable(test_tiler_output test_tiler_output.c)
target_link_libraries(
    test_tiler_output PRIVATE gstelements_tiler nvbufsurface
                              "-Wl,--wrap=nvbuf_surface_ref_internal,--wrap=gst_memory_new_wrapped")
target_include_directories(test_tiler_output PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/tiler
                                                     ${CMAKE_SOURCE_DIR}/libs/surface)
target_compile_options(test_tiler_output PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_tiler_output PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvmultistreamtiler_output COMMAND test_tiler_output)

find_package(PkgConfig REQUIRED)
pkg_check_modules(TILER_PLUGIN_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_nvmultistreamtiler_plugin test_nvmultistreamtiler_plugin.c)
target_link_libraries(test_nvmultistreamtiler_plugin PRIVATE PkgConfig::TILER_PLUGIN_GST)
target_compile_options(test_nvmultistreamtiler_plugin PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvmultistreamtiler_plugin
                           PRIVATE TILER_PLUGIN_PATH="$<TARGET_FILE:gstnvmultistreamtiler>")
add_dependencies(test_nvmultistreamtiler_plugin gstnvmultistreamtiler)
add_test(NAME nvmultistreamtiler_plugin COMMAND test_nvmultistreamtiler_plugin)

if(TARGET gstelements_tiler_hip)
    add_executable(test_nvmultistreamtiler_gpu test_nvmultistreamtiler_gpu.c)
    target_link_libraries(test_nvmultistreamtiler_gpu PRIVATE gstelements_tiler nvbufsurface)
    target_compile_options(test_nvmultistreamtiler_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvmultistreamtiler_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvmultistreamtiler_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvmultistreamtiler_gpu COMMAND test_nvmultistreamtiler_gpu)
    set_tests_properties(nvmultistreamtiler_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvmultistreamtiler test_nvmultistreamtiler_gpu test_tiler_output
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    # Microbenchmark (acceptance evidence, not a CTest case).
    add_executable(bench_nvmultistreamtiler bench_nvmultistreamtiler.c)
    target_link_libraries(bench_nvmultistreamtiler PRIVATE gstelements_tiler nvbufsurface m)
    target_compile_options(bench_nvmultistreamtiler PRIVATE -Wall -Wextra -Werror)
    # GStreamer's link flags carry --export-dynamic. Exported, the linked-in tiler and surface code
    # would take over every call of a --plugin build, so the bench would measure itself whatever
    # plugin it was given.
    target_link_options(bench_nvmultistreamtiler PRIVATE "-Wl,--exclude-libs,ALL")
    set_target_properties(
        bench_nvmultistreamtiler PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES
                                                                "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_executable(test_nvmultistreamtiler_faults test_nvmultistreamtiler_faults.c)
target_link_libraries(test_nvmultistreamtiler_faults PRIVATE gstelements_tiler nvbufsurface
                                                             ${CMAKE_DL_LIBS})
target_include_directories(
    test_nvmultistreamtiler_faults PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/tiler
                                           ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_nvmultistreamtiler_faults
                           PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvmultistreamtiler>")
target_compile_options(test_nvmultistreamtiler_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvmultistreamtiler_faults PRIVATE -Wl,--wrap=gst_buffer_map -Wl,--wrap=gst_video_frame_map
    -Wl,--wrap=NvBufSurfaceMap -Wl,--wrap=gst_nv_tiler_pool_acquire)
set_target_properties(test_nvmultistreamtiler_faults PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_tiler_hip)
    set_target_properties(test_nvmultistreamtiler_faults PROPERTIES HIP_ARCHITECTURES
                                                                    "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_dependencies(test_nvmultistreamtiler_faults gstnvmultistreamtiler)
add_test(NAME nvmultistreamtiler_faults COMMAND test_nvmultistreamtiler_faults)
set_tests_properties(nvmultistreamtiler_faults PROPERTIES TIMEOUT 60)
