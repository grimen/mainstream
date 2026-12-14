get_filename_component(DEWARPER_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

add_executable(test_nvdewarper test_nvdewarper.c)
target_link_libraries(test_nvdewarper PRIVATE gstelements_dewarper)
target_compile_options(test_nvdewarper PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdewarper
                           PRIVATE "DEWARPER_FIXTURE_DIR=\"${DEWARPER_FIXTURE_DIR}\"")
set_target_properties(test_nvdewarper PROPERTIES LINKER_LANGUAGE CXX)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Fault output allocation and a later slot map to verify metadata only advertises views that the
    # portable element actually produced.
    target_compile_definitions(test_nvdewarper PRIVATE DEWARPER_TEST_WRAP_SURFACE_FAILURES=1)
    target_link_options(test_nvdewarper PRIVATE "-Wl,--wrap=NvBufSurfaceCreate"
                        "-Wl,--wrap=NvBufSurfaceMap")
endif()
add_test(NAME nvdewarper COMMAND test_nvdewarper)
set_tests_properties(nvdewarper PROPERTIES TIMEOUT 60)

add_executable(test_nvdewarper_geometry test_nvdewarper_geometry.c)
target_link_libraries(test_nvdewarper_geometry PRIVATE gstelements_dewarper m)
target_compile_options(test_nvdewarper_geometry PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdewarper_geometry
                           PRIVATE "DEWARPER_FIXTURE_DIR=\"${DEWARPER_FIXTURE_DIR}\"")
set_target_properties(test_nvdewarper_geometry PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvdewarper_geometry COMMAND test_nvdewarper_geometry)
set_tests_properties(nvdewarper_geometry PROPERTIES TIMEOUT 60)

if(TARGET gstelements_dewarper_hip)
    add_executable(test_nvdewarper_gpu test_nvdewarper_gpu.c)
    target_link_libraries(test_nvdewarper_gpu PRIVATE gstelements_dewarper nvbufsurface m)
    target_compile_options(test_nvdewarper_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(
        test_nvdewarper_gpu PRIVATE __HIP_PLATFORM_AMD__=1
                                    "DEWARPER_FIXTURE_DIR=\"${DEWARPER_FIXTURE_DIR}\"")
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvdewarper_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvdewarper_gpu COMMAND test_nvdewarper_gpu)
    set_tests_properties(nvdewarper_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvdewarper test_nvdewarper_gpu
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEWARP_GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvdewarper_faults test_nvdewarper_faults.c)
target_link_libraries(test_nvdewarper_faults PRIVATE gstelements_dewarper nvbufsurface
                                                     PkgConfig::DEWARP_GSTCHECK m ${CMAKE_DL_LIBS})
target_include_directories(test_nvdewarper_faults PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_definitions(test_nvdewarper_faults PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvdewarper>")
target_compile_options(test_nvdewarper_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvdewarper_faults
    PRIVATE
    -Wl,--wrap=g_key_file_get_keys
    -Wl,--wrap=g_malloc
    -Wl,--wrap=gst_buffer_map
    -Wl,--wrap=gst_video_frame_map
    -Wl,--wrap=gst_buffer_add_nvds_meta
    -Wl,--wrap=NvBufSurfaceCreate
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=gst_nv_dewarper_fill_job
    -Wl,--wrap=gst_nv_dewarper_remap_plane
    -Wl,--wrap=gst_nv_dewarper_hip_remap)
set_target_properties(test_nvdewarper_faults PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_dewarper_hip)
    set_target_properties(test_nvdewarper_faults PROPERTIES HIP_ARCHITECTURES
                                                            "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_dependencies(test_nvdewarper_faults gstnvdewarper)
add_test(NAME nvdewarper_faults COMMAND test_nvdewarper_faults)
set_tests_properties(nvdewarper_faults PROPERTIES TIMEOUT 60 ENVIRONMENT "HIP_VISIBLE_DEVICES=0")
