find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvdsosd test_nvdsosd.c)
target_link_libraries(test_nvdsosd PRIVATE gstelements_osd PkgConfig::GSTCHECK)
target_compile_options(test_nvdsosd PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsosd COMMAND test_nvdsosd)

pkg_check_modules(TEE_NVMM_ALLOC REQUIRED IMPORTED_TARGET gstreamer-allocators-1.0)
add_executable(test_nvdsosd_tee_nvmm test_nvdsosd_tee_nvmm.c)
target_link_libraries(test_nvdsosd_tee_nvmm PRIVATE PkgConfig::GSTCHECK PkgConfig::TEE_NVMM_ALLOC
                       nvbufsurface)
if(TARGET hip::host)
    target_link_libraries(test_nvdsosd_tee_nvmm PRIVATE hip::host)
endif()
find_path(TEE_NVMM_HIP_INCLUDE hip/hip_runtime_api.h HINTS /opt/rocm/include)
if(TEE_NVMM_HIP_INCLUDE)
    target_include_directories(test_nvdsosd_tee_nvmm PRIVATE ${TEE_NVMM_HIP_INCLUDE})
endif()
target_compile_options(test_nvdsosd_tee_nvmm PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdsosd_tee_nvmm PRIVATE
    MAINSTREAM_REPO_ROOT="${CMAKE_SOURCE_DIR}/.." __HIP_PLATFORM_AMD__=1)
add_dependencies(test_nvdsosd_tee_nvmm gstnvvideoconvert gstnvdsosd)
add_test(NAME nvdsosd_tee_nvmm COMMAND test_nvdsosd_tee_nvmm)
set_tests_properties(nvdsosd_tee_nvmm PROPERTIES TIMEOUT 60
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;HIP_VISIBLE_DEVICES=0")

# Boxes drawn on HIP NVMM frames reach device and host consumers downstream.
add_executable(test_nvdsosd_nvmm_draw test_nvdsosd_nvmm_draw.c)
target_link_libraries(test_nvdsosd_nvmm_draw PRIVATE PkgConfig::GSTCHECK nvdsgst_meta nvds_meta)
target_include_directories(test_nvdsosd_nvmm_draw PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_nvdsosd_nvmm_draw PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdsosd_nvmm_draw gstnvvideoconvert gstnvdsosd gstnvmultistream
                 gstnvmultistreamtiler)
add_test(NAME nvdsosd_nvmm_draw COMMAND test_nvdsosd_nvmm_draw)
set_tests_properties(nvdsosd_nvmm_draw PROPERTIES TIMEOUT 120 LABELS hardware
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;HIP_VISIBLE_DEVICES=0")

# NVMM surface draw: injected map, unmap and HIP draw failures.
add_executable(test_nvdsosd_nvmm_faults test_nvdsosd_nvmm_faults.c)
target_link_libraries(test_nvdsosd_nvmm_faults PRIVATE gstelements_osd gstelements_mux
                      PkgConfig::GSTCHECK)
target_compile_options(test_nvdsosd_nvmm_faults PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvdsosd_nvmm_faults PROPERTIES LINKER_LANGUAGE CXX)
target_link_options(test_nvdsosd_nvmm_faults PRIVATE "-Wl,--wrap=NvBufSurfaceMap"
                    "-Wl,--wrap=NvBufSurfaceUnMap" "-Wl,--wrap=gst_video_frame_copy"
                    "-Wl,--wrap=gst_video_frame_map")
get_target_property(OSD_NVMM_FAULTS_DEFS gstelements_osd INTERFACE_COMPILE_DEFINITIONS)
if(OSD_NVMM_FAULTS_DEFS MATCHES "HAVE_NVLL_OSD_HIP")
    target_link_options(test_nvdsosd_nvmm_faults PRIVATE "-Wl,--wrap=osd_gpu_draw_rgba_device"
                        "-Wl,--wrap=osd_gpu_draw_rgba_device_overlays"
                        "-Wl,--wrap=osd_gpu_available")
    set_target_properties(test_nvdsosd_nvmm_faults PROPERTIES
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvdsosd_nvmm_faults COMMAND test_nvdsosd_nvmm_faults)
set_tests_properties(nvdsosd_nvmm_faults PROPERTIES ENVIRONMENT "HIP_VISIBLE_DEVICES=0")

# Batched NVMM input: each frame meta draws on surfaceList[batch_id].
add_executable(test_nvdsosd_nvmm_batch test_nvdsosd_nvmm_batch.c)
target_link_libraries(test_nvdsosd_nvmm_batch PRIVATE gstelements_osd gstelements_mux
                      PkgConfig::GSTCHECK)
target_compile_options(test_nvdsosd_nvmm_batch PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvdsosd_nvmm_batch PROPERTIES LINKER_LANGUAGE CXX)
if(OSD_NVMM_FAULTS_DEFS MATCHES "HAVE_NVLL_OSD_HIP")
    target_link_options(test_nvdsosd_nvmm_batch PRIVATE "-Wl,--wrap=osd_gpu_draw_rgba_device"
                        "-Wl,--wrap=osd_gpu_draw_rgba")
    set_target_properties(test_nvdsosd_nvmm_batch PROPERTIES
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvdsosd_nvmm_batch COMMAND test_nvdsosd_nvmm_batch)
set_tests_properties(nvdsosd_nvmm_batch PROPERTIES ENVIRONMENT "HIP_VISIBLE_DEVICES=0")

add_executable(test_osd_text test_osd_text.c)
target_link_libraries(test_osd_text PRIVATE gstelements_osd)
target_compile_options(test_osd_text PRIVATE -Wall -Wextra -Werror)
add_test(NAME osd_text COMMAND test_osd_text)

add_executable(test_nvdsosd_cpu_draw test_nvdsosd_cpu_draw.c)
target_link_libraries(test_nvdsosd_cpu_draw PRIVATE gstelements_osd PkgConfig::GSTCHECK)
target_compile_options(test_nvdsosd_cpu_draw PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsosd_cpu_draw COMMAND test_nvdsosd_cpu_draw)

if(TARGET nvll_osd_hip_kernels)
    add_executable(test_nvdsosd_gpu test_nvdsosd_gpu.c)
    target_link_libraries(test_nvdsosd_gpu PRIVATE gstelements_osd PkgConfig::GSTCHECK)
    target_compile_options(test_nvdsosd_gpu PRIVATE -Wall -Wextra -Werror)
    if(CMAKE_HIP_ARCHITECTURES)
        set_target_properties(test_nvdsosd_gpu PROPERTIES LINKER_LANGUAGE CXX
                              HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    endif()
    add_test(NAME nvdsosd_gpu COMMAND test_nvdsosd_gpu)
    set_tests_properties(nvdsosd_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP"
                          ENVIRONMENT "HIP_VISIBLE_DEVICES=0")

    add_executable(test_osd_gpu_text test_osd_gpu_text.c)
    target_link_libraries(test_osd_gpu_text PRIVATE gstelements_osd)
    if(TARGET hip::host)
        target_link_libraries(test_osd_gpu_text PRIVATE hip::host)
    endif()
    target_compile_options(test_osd_gpu_text PRIVATE -Wall -Wextra -Werror)
    if(CMAKE_HIP_ARCHITECTURES)
        set_target_properties(test_osd_gpu_text PROPERTIES LINKER_LANGUAGE CXX
                              HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    endif()
    add_test(NAME osd_gpu_text COMMAND test_osd_gpu_text)
    set_tests_properties(osd_gpu_text PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP"
                          ENVIRONMENT "HIP_VISIBLE_DEVICES=0")

    add_executable(test_osd_gpu_host test_osd_gpu_host.c)
    target_link_libraries(test_osd_gpu_host PRIVATE gstelements_osd)
    target_compile_options(test_osd_gpu_host PRIVATE -Wall -Wextra -Werror)
    if(CMAKE_HIP_ARCHITECTURES)
        set_target_properties(test_osd_gpu_host PROPERTIES LINKER_LANGUAGE CXX
                              HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    endif()
    add_test(NAME osd_gpu_host COMMAND test_osd_gpu_host)
endif()

add_executable(test_nvdsosd_shapes test_nvdsosd_shapes.c)
target_link_libraries(test_nvdsosd_shapes PRIVATE gstelements_osd PkgConfig::GSTCHECK)
target_compile_options(test_nvdsosd_shapes PRIVATE -Wall -Wextra -Werror)
if(TARGET nvll_osd_hip_kernels AND CMAKE_HIP_ARCHITECTURES)
    set_target_properties(test_nvdsosd_shapes PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvdsosd_shapes COMMAND test_nvdsosd_shapes)
