add_executable(test_nvbufsurface test_nvbufsurface.c)
target_include_directories(test_nvbufsurface PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvbufsurface PRIVATE nvbufsurface)
target_compile_options(test_nvbufsurface PRIVATE -Wall -Wextra -Werror)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(TEST_EGL QUIET egl)
    pkg_check_modules(TEST_GBM QUIET gbm)
endif()
if(TEST_EGL_FOUND AND TEST_GBM_FOUND)
    target_compile_definitions(test_nvbufsurface PRIVATE HAVE_EGL=1 HAVE_GBM=1)
    target_include_directories(test_nvbufsurface PRIVATE ${TEST_EGL_INCLUDE_DIRS}
                                                         ${TEST_GBM_INCLUDE_DIRS})
    target_link_directories(test_nvbufsurface PRIVATE ${TEST_EGL_LIBRARY_DIRS}
                          ${TEST_GBM_LIBRARY_DIRS})
    target_link_libraries(test_nvbufsurface PRIVATE ${TEST_EGL_LIBRARIES} ${TEST_GBM_LIBRARIES})
endif()

add_test(NAME nvbufsurface COMMAND test_nvbufsurface)

add_executable(test_nvbufsurface_copy test_nvbufsurface_copy.c)
target_include_directories(test_nvbufsurface_copy PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvbufsurface_copy PRIVATE nvbufsurface)
target_compile_options(test_nvbufsurface_copy PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvbufsurface_copy COMMAND test_nvbufsurface_copy)

# On an AMD hardware host, a skipped device path must fail the local gate.
file(GLOB NVBUFSURFACE_RENDER_NODES "/dev/dri/renderD*")
if(EXISTS "/dev/kfd" AND NVBUFSURFACE_RENDER_NODES)
    add_test(NAME nvbufsurface_copy_amd COMMAND test_nvbufsurface_copy)
    set_tests_properties(nvbufsurface_copy_amd PROPERTIES
                         ENVIRONMENT "MAINSTREAM_REQUIRE_AMD_COPY=1;MAINSTREAM_COPY_GPU_ID=0"
                         LABELS hardware)
endif()

add_executable(test_map_contract test_map_contract.c)
target_include_directories(test_map_contract PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(test_map_contract PRIVATE nvbufsurface)
target_compile_options(test_map_contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvbufsurface_map_contract COMMAND test_map_contract)

# This contract test fakes EGL image ownership and needs no render device.
# It compiles the internal adapter directly because production only enables
# the adapter when VA/HIP are available together.
if(TEST_EGL_FOUND AND TEST_GBM_FOUND)
    pkg_check_modules(TEST_DRM QUIET libdrm)
    if(TEST_DRM_FOUND)
        add_executable(test_map_egl_rollback test_map_egl_rollback.c)
        target_include_directories(test_map_egl_rollback PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/libs/surface
                                   ${TEST_EGL_INCLUDE_DIRS} ${TEST_GBM_INCLUDE_DIRS}
                                   ${TEST_DRM_INCLUDE_DIRS})
        target_link_libraries(test_map_egl_rollback PRIVATE
                              ${TEST_EGL_LIBRARIES} ${TEST_GBM_LIBRARIES})
        target_compile_options(test_map_egl_rollback PRIVATE -Wall -Wextra -Werror)
        add_test(NAME map_egl_rollback COMMAND test_map_egl_rollback)
    endif()
endif()
