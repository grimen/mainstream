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

add_executable(test_nvblender_faults test_nvblender_faults.c)
target_link_libraries(test_nvblender_faults PRIVATE gstelements_blender nvbufsurface
                                                    ${CMAKE_DL_LIBS})
target_compile_definitions(test_nvblender_faults PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvblender>")
target_compile_options(test_nvblender_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvblender_faults PRIVATE -Wl,--wrap=gst_buffer_new_allocate
                    -Wl,--wrap=gst_video_frame_map -Wl,--wrap=gst_pad_push_event)
set_target_properties(test_nvblender_faults PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_blender_hip)
    set_target_properties(test_nvblender_faults PROPERTIES HIP_ARCHITECTURES
                                                           "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_dependencies(test_nvblender_faults gstnvblender)
add_test(NAME nvblender_faults COMMAND test_nvblender_faults)
set_tests_properties(nvblender_faults PROPERTIES TIMEOUT 30)
