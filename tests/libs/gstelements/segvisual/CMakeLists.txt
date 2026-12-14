find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)
add_executable(test_nvsegvisual test_nvsegvisual.c)
target_link_libraries(test_nvsegvisual PRIVATE gstelements_segvisual PkgConfig::GSTCHECK)
target_compile_options(test_nvsegvisual PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvsegvisual PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvsegvisual COMMAND test_nvsegvisual)

add_test(NAME nvsegvisual_host COMMAND test_nvsegvisual)
set_tests_properties(nvsegvisual_host PROPERTIES ENVIRONMENT
                                                 "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")

if(TARGET gstelements_segvisual_hip)
    add_executable(test_nvsegvisual_gpu test_nvsegvisual_gpu.c)
    target_link_libraries(test_nvsegvisual_gpu PRIVATE gstelements_segvisual PkgConfig::GSTCHECK
                                                       nvbufsurface)
    target_compile_options(test_nvsegvisual_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvsegvisual_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvsegvisual_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvsegvisual_gpu COMMAND test_nvsegvisual_gpu)
    set_tests_properties(nvsegvisual_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvsegvisual test_nvsegvisual_gpu
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
