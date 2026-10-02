find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvdsosd test_nvdsosd.c)
target_link_libraries(test_nvdsosd PRIVATE gstelements_osd PkgConfig::GSTCHECK)
target_compile_options(test_nvdsosd PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsosd COMMAND test_nvdsosd)

add_executable(test_osd_text test_osd_text.c)
target_link_libraries(test_osd_text PRIVATE gstelements_osd)
target_compile_options(test_osd_text PRIVATE -Wall -Wextra -Werror)
add_test(NAME osd_text COMMAND test_osd_text)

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
endif()
