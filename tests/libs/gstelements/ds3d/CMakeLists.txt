get_filename_component(DS3D_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

add_executable(test_nvds3d test_nvds3d.c)
target_link_libraries(test_nvds3d PRIVATE gstelements_ds3d)
target_compile_options(test_nvds3d PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvds3d PRIVATE "DS3D_FIXTURE_DIR=\"${DS3D_FIXTURE_DIR}\"")
set_target_properties(test_nvds3d PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvds3d COMMAND test_nvds3d)
set_tests_properties(nvds3d PROPERTIES TIMEOUT 60)

add_executable(test_nvds3d_mixer test_nvds3d_mixer.c)
target_link_libraries(test_nvds3d_mixer PRIVATE gstelements_ds3d)
target_compile_options(test_nvds3d_mixer PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvds3d_mixer PRIVATE "DS3D_FIXTURE_DIR=\"${DS3D_FIXTURE_DIR}\"")
set_target_properties(test_nvds3d_mixer PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvds3d_mixer COMMAND test_nvds3d_mixer)
set_tests_properties(nvds3d_mixer PROPERTIES TIMEOUT 60)

add_executable(test_ds3d_datamap test_ds3d_datamap.cpp)
target_link_libraries(test_ds3d_datamap PRIVATE gstelements_ds3d)
# The open DS3D headers are third-party code: include them as system headers.
target_include_directories(test_ds3d_datamap SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_ds3d_datamap PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_ds3d_datamap PRIVATE NDEBUG
                                                     "DS3D_FIXTURE_DIR=\"${DS3D_FIXTURE_DIR}\"")
set_target_properties(test_ds3d_datamap PROPERTIES CXX_STANDARD 17)
add_test(NAME nvds3d_datamap COMMAND test_ds3d_datamap)
set_tests_properties(nvds3d_datamap PROPERTIES TIMEOUT 120)

add_executable(test_ds3d_scale test_ds3d_scale.cpp)
target_link_libraries(test_ds3d_scale PRIVATE gstelements_ds3d)
target_include_directories(test_ds3d_scale SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
# GCC 16 reports -Warray-bounds inside the frozen ds3d headers once GuardDataMap::getGuardData and
# ~GuardDataT are inlined into this test (a 16-byte abiRefCast read through SharedRefObj). The
# headers cannot change, so only this target keeps that warning from failing the build.
target_compile_options(test_ds3d_scale PRIVATE -Wall -Wextra -Werror -Wno-array-bounds)
target_compile_definitions(test_ds3d_scale PRIVATE NDEBUG)
target_link_options(test_ds3d_scale PRIVATE -Wl,--wrap=gst_buffer_map
                    -Wl,--wrap=gst_buffer_new_allocate -Wl,--wrap=gst_nvds3d_hip_scale_device)
set_target_properties(test_ds3d_scale PROPERTIES CXX_STANDARD 17)
add_test(NAME nvds3d_scale COMMAND test_ds3d_scale)
set_tests_properties(nvds3d_scale PROPERTIES TIMEOUT 60)

add_executable(test_ds3d_render test_ds3d_render.cpp)
target_link_libraries(test_ds3d_render PRIVATE gstelements_ds3d)
target_include_directories(test_ds3d_render SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_ds3d_render PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_ds3d_render PRIVATE NDEBUG)
target_link_options(test_ds3d_render PRIVATE -Wl,--wrap=gst_app_sink_pull_preroll)
set_target_properties(test_ds3d_render PROPERTIES CXX_STANDARD 17)
add_test(NAME nvds3d_render COMMAND test_ds3d_render)
set_tests_properties(nvds3d_render PROPERTIES TIMEOUT 60)

find_package(PkgConfig REQUIRED)
pkg_check_modules(DS3D_TEST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_nvds3d_plugin test_nvds3d_plugin.c)
target_link_libraries(test_nvds3d_plugin PRIVATE PkgConfig::DS3D_TEST_GST)
target_compile_options(test_nvds3d_plugin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds3d_plugin COMMAND test_nvds3d_plugin $<TARGET_FILE:gstnvds3d>)
set_tests_properties(nvds3d_plugin PROPERTIES TIMEOUT 60)

add_executable(test_ds3d_faults test_ds3d_faults.cpp)
target_link_libraries(test_ds3d_faults PRIVATE gstelements_ds3d ${CMAKE_DL_LIBS})
target_include_directories(
    test_ds3d_faults SYSTEM BEFORE
    PRIVATE ${CMAKE_SOURCE_DIR}/../includes
            ${CMAKE_SOURCE_DIR}/../tests/apps/lidar_inference/cuda_shim /opt/rocm/include)
target_compile_options(test_ds3d_faults PRIVATE -Wall -Wextra -Werror -Wno-array-bounds)
target_compile_definitions(test_ds3d_faults PRIVATE NDEBUG
                                                    "DS3D_PLUGIN_SO=\"$<TARGET_FILE:gstnvds3d>\"")
target_link_options(
    test_ds3d_faults
    PRIVATE
    -Wl,--wrap=gst_buffer_new_allocate
    -Wl,--wrap=gst_buffer_map
    -Wl,--wrap=gst_buffer_add_meta
    -Wl,--wrap=gst_meta_register
    -Wl,--wrap=gst_app_src_push_buffer
    -Wl,--wrap=gst_pad_new_from_template
    -Wl,--wrap=gst_element_add_pad
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym)
set_target_properties(test_ds3d_faults PROPERTIES CXX_STANDARD 17)
add_dependencies(test_ds3d_faults gstnvds3d)
add_test(NAME nvds3d_faults COMMAND test_ds3d_faults)
set_tests_properties(nvds3d_faults PROPERTIES TIMEOUT 60)

if(TARGET gstelements_ds3d_hip)
    add_executable(test_nvds3d_gpu test_nvds3d_gpu.c)
    target_link_libraries(test_nvds3d_gpu PRIVATE gstelements_ds3d)
    target_compile_options(test_nvds3d_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvds3d_gpu PRIVATE "DS3D_FIXTURE_DIR=\"${DS3D_FIXTURE_DIR}\"")
    add_test(NAME nvds3d_gpu COMMAND test_nvds3d_gpu)
    set_tests_properties(nvds3d_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
    add_executable(test_ds3d_scale_gpu test_ds3d_scale_gpu.cpp)
    target_link_libraries(test_ds3d_scale_gpu PRIVATE gstelements_ds3d)
    target_include_directories(test_ds3d_scale_gpu SYSTEM BEFORE
                               PRIVATE ${CMAKE_SOURCE_DIR}/../includes /opt/rocm/include)
    target_compile_options(test_ds3d_scale_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_ds3d_scale_gpu PRIVATE NDEBUG __HIP_PLATFORM_AMD__)
    set_target_properties(test_ds3d_scale_gpu PROPERTIES CXX_STANDARD 17)
    add_test(NAME nvds3d_scale_gpu COMMAND test_ds3d_scale_gpu)
    set_tests_properties(nvds3d_scale_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
    if(TARGET nvds_lidarfileread)
        add_executable(test_ds3d_lidar_cuda_shim test_ds3d_lidar_cuda_shim.cpp)
        target_include_directories(test_ds3d_lidar_cuda_shim
                                   PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/ds3d/lidar_cuda)
        target_link_libraries(test_ds3d_lidar_cuda_shim PRIVATE nvds_lidarfileread)
        target_compile_options(test_ds3d_lidar_cuda_shim PRIVATE -Wall -Wextra -Werror)
        add_test(NAME nvds3d_lidar_cuda_shim COMMAND test_ds3d_lidar_cuda_shim)
        set_tests_properties(nvds3d_lidar_cuda_shim PROPERTIES TIMEOUT 60)
        add_executable(test_ds3d_lidar_cuda_faults test_ds3d_lidar_cuda_faults.cpp)
        target_include_directories(test_ds3d_lidar_cuda_faults
                                   PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/ds3d/lidar_cuda)
        target_include_directories(test_ds3d_lidar_cuda_faults SYSTEM BEFORE
                                   PRIVATE /opt/rocm/include)
        target_link_libraries(test_ds3d_lidar_cuda_faults PRIVATE nvds_lidarfileread
                                                                  ${CMAKE_DL_LIBS})
        target_compile_options(test_ds3d_lidar_cuda_faults PRIVATE -Wall -Wextra -Werror)
        target_link_options(test_ds3d_lidar_cuda_faults PRIVATE -rdynamic)
        add_test(NAME nvds3d_lidar_cuda_faults COMMAND test_ds3d_lidar_cuda_faults)
        set_tests_properties(nvds3d_lidar_cuda_faults PROPERTIES TIMEOUT 60)
    endif()
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvds3d test_nvds3d_gpu test_ds3d_scale_gpu
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
