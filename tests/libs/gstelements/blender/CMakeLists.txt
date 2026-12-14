add_executable(test_nvblender test_nvblender.c)
target_link_libraries(test_nvblender PRIVATE gstelements_blender)
target_compile_options(test_nvblender PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvblender PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvblender COMMAND test_nvblender)

add_test(NAME nvblender_host COMMAND test_nvblender)
set_tests_properties(nvblender_host PROPERTIES ENVIRONMENT
                                               "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")

if(TARGET gstelements_blender_hip)
    add_executable(test_nvblender_gpu test_nvblender_gpu.c)
    target_link_libraries(test_nvblender_gpu PRIVATE gstelements_blender nvbufsurface)
    target_compile_options(test_nvblender_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvblender_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvblender_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvblender_gpu COMMAND test_nvblender_gpu)
    set_tests_properties(nvblender_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvblender test_nvblender_gpu PROPERTIES LINKER_LANGUAGE CXX
                                                     HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
