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

add_executable(test_nvsegvisual_faults test_nvsegvisual_faults.c)
target_link_libraries(test_nvsegvisual_faults PRIVATE gstelements_segvisual nvbufsurface dl)
target_include_directories(test_nvsegvisual_faults
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/segvisual)
target_compile_options(test_nvsegvisual_faults PRIVATE -Wall -Wextra -Werror
                                                       -Wno-missing-field-initializers)
target_compile_definitions(test_nvsegvisual_faults
                           PRIVATE "SEGVIS_PLUGIN_SO=\"$<TARGET_FILE:gstnvsegvisual>\"")
target_link_options(test_nvsegvisual_faults PRIVATE -Wl,--wrap=gst_nv_segvisual_hip_overlay
                    -Wl,--wrap=gst_nv_segvisual_hip_overlay_mask)
add_dependencies(test_nvsegvisual_faults gstnvsegvisual)
set_target_properties(test_nvsegvisual_faults PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_segvisual_hip)
    set_target_properties(test_nvsegvisual_faults PROPERTIES HIP_ARCHITECTURES
                                                             "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvsegvisual_faults COMMAND test_nvsegvisual_faults)
set_tests_properties(nvsegvisual_faults PROPERTIES TIMEOUT 60)
