get_filename_component(DS3D_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

add_executable(test_nvds3d test_nvds3d.c)
target_link_libraries(test_nvds3d PRIVATE gstelements_ds3d)
target_compile_options(test_nvds3d PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvds3d PRIVATE "DS3D_FIXTURE_DIR=\"${DS3D_FIXTURE_DIR}\"")
set_target_properties(test_nvds3d PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME nvds3d COMMAND test_nvds3d)
set_tests_properties(nvds3d PROPERTIES TIMEOUT 60)

if(TARGET gstelements_ds3d_hip)
    add_executable(test_nvds3d_gpu test_nvds3d_gpu.c)
    target_link_libraries(test_nvds3d_gpu PRIVATE gstelements_ds3d)
    target_compile_options(test_nvds3d_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvds3d_gpu PRIVATE
                               "DS3D_FIXTURE_DIR=\"${DS3D_FIXTURE_DIR}\"")
    add_test(NAME nvds3d_gpu COMMAND test_nvds3d_gpu)
    set_tests_properties(nvds3d_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(test_nvds3d test_nvds3d_gpu PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
