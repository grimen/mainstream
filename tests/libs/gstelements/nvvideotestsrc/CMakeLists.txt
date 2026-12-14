add_executable(test_nvvideotestsrc test_nvvideotestsrc.c)
target_link_libraries(test_nvvideotestsrc PRIVATE gstelements_nvvideotestsrc)
target_compile_options(test_nvvideotestsrc PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvvideotestsrc PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvvideotestsrc COMMAND test_nvvideotestsrc)
set_tests_properties(nvvideotestsrc PROPERTIES TIMEOUT 60)

add_test(NAME nvvideotestsrc_host COMMAND test_nvvideotestsrc)
set_tests_properties(nvvideotestsrc_host PROPERTIES TIMEOUT 60 ENVIRONMENT
                                                    "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")

if(TARGET gstelements_nvvideotestsrc_hip)
    add_executable(test_nvvideotestsrc_gpu test_nvvideotestsrc_gpu.c)
    target_link_libraries(test_nvvideotestsrc_gpu PRIVATE gstelements_nvvideotestsrc nvbufsurface)
    target_compile_options(test_nvvideotestsrc_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvvideotestsrc_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvvideotestsrc_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_test(NAME nvvideotestsrc_gpu COMMAND test_nvvideotestsrc_gpu)
    set_tests_properties(nvvideotestsrc_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvvideotestsrc test_nvvideotestsrc_gpu
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
