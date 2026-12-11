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
