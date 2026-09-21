find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)

add_executable(test_nvdsvideotemplate test_nvdsvideotemplate.c)
target_link_libraries(test_nvdsvideotemplate PRIVATE gstelements_videotemplate PkgConfig::GST)
target_compile_options(test_nvdsvideotemplate PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdsvideotemplate PRIVATE
                           IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>"
                           FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_dependencies(test_nvdsvideotemplate nvdscustom_identity)
add_test(NAME nvdsvideotemplate COMMAND test_nvdsvideotemplate)
set_tests_properties(nvdsvideotemplate PROPERTIES TIMEOUT 60)

if(TARGET gstelements_videotemplate_hip)
    add_executable(test_nvdsvideotemplate_gpu test_nvdsvideotemplate_gpu.c)
    target_link_libraries(test_nvdsvideotemplate_gpu PRIVATE gstelements_videotemplate nvbufsurface
                          PkgConfig::GST)
    target_compile_options(test_nvdsvideotemplate_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvdsvideotemplate_gpu PRIVATE __HIP_PLATFORM_AMD__=1
                               IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>")
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvdsvideotemplate_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_dependencies(test_nvdsvideotemplate_gpu nvdscustom_identity)
    add_test(NAME nvdsvideotemplate_gpu COMMAND test_nvdsvideotemplate_gpu)
    set_tests_properties(nvdsvideotemplate_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(test_nvdsvideotemplate test_nvdsvideotemplate_gpu PROPERTIES
                          LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
