find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)

add_library(dsexample_testlib MODULE dsexample_testlib.c)
target_include_directories(dsexample_testlib
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/videotemplate)
target_link_libraries(dsexample_testlib PRIVATE PkgConfig::GST)
target_compile_options(dsexample_testlib PRIVATE -Wall -Wextra -Werror)

add_executable(test_dsexample test_dsexample.c)
target_link_libraries(test_dsexample PRIVATE gstelements_dsexample PkgConfig::GST ${CMAKE_DL_LIBS})
set_target_properties(test_dsexample PROPERTIES LINKER_LANGUAGE CXX)
target_compile_options(test_dsexample PRIVATE -Wall -Wextra -Werror)
target_link_options(test_dsexample PRIVATE -Wl,--wrap=dsexample_opencv_enabled
                    -Wl,--wrap=dsexample_blur_buffer)
target_compile_definitions(
    test_dsexample
    PRIVATE IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>"
            CONTRACT_LIB="$<TARGET_FILE:nvdscustom_contract>"
            TEST_LIB="$<TARGET_FILE:dsexample_testlib>" SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(test_dsexample nvdscustom_identity nvdscustom_contract dsexample_testlib)
add_test(NAME dsexample COMMAND test_dsexample)
set_tests_properties(dsexample PROPERTIES TIMEOUT 60)

# dsexample_copy_rgba with NvBufSurface calls wrapped for fault injection.
pkg_check_modules(OPENCV5 QUIET opencv5)
add_executable(test_dsexample_rgba test_dsexample_rgba.c opencv_alloc_fault.cpp)
target_link_libraries(test_dsexample_rgba PRIVATE gstelements_dsexample PkgConfig::GST)
if(OPENCV5_FOUND)
    target_include_directories(test_dsexample_rgba PRIVATE ${OPENCV5_INCLUDE_DIRS})
endif()
set_target_properties(test_dsexample_rgba PROPERTIES LINKER_LANGUAGE CXX)
target_compile_options(test_dsexample_rgba PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_dsexample_rgba
    PRIVATE
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=NvBufSurfaceSyncForCpu
    -Wl,--wrap=NvBufSurfaceUnMap
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym)
target_link_libraries(test_dsexample_rgba PRIVATE ${CMAKE_DL_LIBS})
add_test(NAME dsexample_rgba COMMAND test_dsexample_rgba)
add_test(NAME dsexample_rgba_no_hip COMMAND test_dsexample_rgba no-hip-runtime)
add_test(NAME dsexample_rgba_hip_stub COMMAND test_dsexample_rgba hip-stub)
set_tests_properties(dsexample_rgba dsexample_rgba_no_hip dsexample_rgba_hip_stub PROPERTIES TIMEOUT
                                                                                             60)

# The plugin module loaded through the registry.
add_executable(test_dsexample_plugin test_dsexample_plugin.c)
target_link_libraries(test_dsexample_plugin PRIVATE PkgConfig::GST ${CMAKE_DL_LIBS})
target_compile_options(test_dsexample_plugin PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_dsexample_plugin PRIVATE PLUGIN_FILE="$<TARGET_FILE:gstdsexample>"
                                                         SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(test_dsexample_plugin gstdsexample)
add_test(NAME dsexample_plugin COMMAND test_dsexample_plugin)
add_test(NAME dsexample_plugin_static COMMAND test_dsexample_plugin static)
set_tests_properties(
    dsexample_plugin dsexample_plugin_static
    PROPERTIES
        TIMEOUT 60 ENVIRONMENT
        "GST_PLUGIN_PATH=;GST_REGISTRY=${CMAKE_CURRENT_BINARY_DIR}/dsexample_plugin_registry.bin")
