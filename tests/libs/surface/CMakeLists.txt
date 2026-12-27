add_executable(test_nvbufsurface test_nvbufsurface.c)
target_include_directories(test_nvbufsurface
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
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
target_include_directories(test_nvbufsurface_copy
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvbufsurface_copy PRIVATE nvbufsurface)
target_compile_options(test_nvbufsurface_copy PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvbufsurface_copy COMMAND test_nvbufsurface_copy)

# On an AMD hardware host, a skipped device path must fail the local gate.
file(GLOB NVBUFSURFACE_RENDER_NODES "/dev/dri/renderD*")
if(EXISTS "/dev/kfd" AND NVBUFSURFACE_RENDER_NODES)
    add_test(NAME nvbufsurface_copy_amd COMMAND test_nvbufsurface_copy)
    set_tests_properties(
        nvbufsurface_copy_amd
        PROPERTIES ENVIRONMENT "MAINSTREAM_REQUIRE_AMD_COPY=1;MAINSTREAM_COPY_GPU_ID=0" LABELS
                   hardware)
endif()

add_executable(test_map_contract test_map_contract.c)
target_include_directories(test_map_contract PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(test_map_contract PRIVATE nvbufsurface)
target_compile_options(test_map_contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvbufsurface_map_contract COMMAND test_map_contract)

find_path(SYNC_HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
find_library(SYNC_HIP_LIBRARY amdhip64 HINTS /opt/rocm/lib)
if(SYNC_HIP_INCLUDE_DIR AND SYNC_HIP_LIBRARY)
    add_executable(test_nvbufsurface_sync_amd test_nvbufsurface_sync_amd.c)
    target_include_directories(
        test_nvbufsurface_sync_amd PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
                                           ${SYNC_HIP_INCLUDE_DIR})
    target_compile_definitions(test_nvbufsurface_sync_amd PRIVATE __HIP_PLATFORM_AMD__=1)
    target_link_libraries(test_nvbufsurface_sync_amd PRIVATE nvbufsurface ${SYNC_HIP_LIBRARY})
    target_compile_options(test_nvbufsurface_sync_amd PRIVATE -Wall -Wextra -Werror)
    add_test(NAME nvbufsurface_sync_amd COMMAND test_nvbufsurface_sync_amd)
    set_tests_properties(nvbufsurface_sync_amd PROPERTIES SKIP_RETURN_CODE 77)
    if(EXISTS "/dev/kfd" AND NVBUFSURFACE_RENDER_NODES)
        add_test(NAME nvbufsurface_sync_amd_required COMMAND test_nvbufsurface_sync_amd)
        set_tests_properties(
            nvbufsurface_sync_amd_required
            PROPERTIES ENVIRONMENT "MAINSTREAM_REQUIRE_AMD_SYNC=1;MAINSTREAM_SYNC_GPU_ID=0" LABELS
                       hardware)
    endif()
endif()

add_executable(test_nvbufsurface_egl_hw test_nvbufsurface_egl_hw.c)
target_include_directories(test_nvbufsurface_egl_hw
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(test_nvbufsurface_egl_hw PRIVATE nvbufsurface)
target_compile_options(test_nvbufsurface_egl_hw PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvbufsurface_egl_host COMMAND test_nvbufsurface_egl_hw --host-only)

# This contract test fakes EGL image ownership and needs no render device. It compiles the internal
# adapter directly because production only enables the adapter when VA/HIP are available together.
if(TEST_EGL_FOUND AND TEST_GBM_FOUND)
    pkg_check_modules(TEST_DRM QUIET libdrm)
    if(TEST_DRM_FOUND)
        add_test(NAME nvbufsurface_egl_hw COMMAND test_nvbufsurface_egl_hw)
        set_tests_properties(nvbufsurface_egl_hw PROPERTIES SKIP_RETURN_CODE 77)

        add_executable(test_map_egl_rollback test_map_egl_rollback.c)
        target_include_directories(
            test_map_egl_rollback
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes
                    ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/libs/surface ${TEST_EGL_INCLUDE_DIRS}
                    ${TEST_GBM_INCLUDE_DIRS} ${TEST_DRM_INCLUDE_DIRS})
        target_link_libraries(test_map_egl_rollback PRIVATE ${TEST_EGL_LIBRARIES}
                                                            ${TEST_GBM_LIBRARIES})
        target_compile_options(test_map_egl_rollback PRIVATE -Wall -Wextra -Werror)
        add_test(NAME map_egl_rollback COMMAND test_map_egl_rollback)
    endif()
endif()

add_executable(test_allocate_contract test_allocate_contract.c)
target_link_libraries(test_allocate_contract PRIVATE nvbufsurface)
target_compile_options(test_allocate_contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME surface_allocate_contract COMMAND test_allocate_contract)
# Explicit hardware runs: test_allocate_contract <HIP gpuId>. Never skip failures.

find_path(SURFACE_TEST_HIP_INCLUDE hip/hip_runtime_api.h HINTS /opt/rocm/include)
find_library(SURFACE_TEST_HIP_LIBRARY amdhip64 HINTS /opt/rocm/lib)
if(SURFACE_TEST_HIP_INCLUDE AND SURFACE_TEST_HIP_LIBRARY)
    target_compile_definitions(test_allocate_contract PRIVATE HAVE_HIP=1 __HIP_PLATFORM_AMD__=1)
    target_include_directories(test_allocate_contract PRIVATE ${SURFACE_TEST_HIP_INCLUDE})
    target_link_libraries(test_allocate_contract PRIVATE ${SURFACE_TEST_HIP_LIBRARY})
endif()

if(PkgConfig_FOUND
   AND SURFACE_TEST_HIP_INCLUDE
   AND SURFACE_TEST_HIP_LIBRARY)
    pkg_check_modules(SURFACE_TEST_VA QUIET libva libva-drm libdrm)
    if(SURFACE_TEST_VA_FOUND)
        add_executable(test_va_destroy test_va_destroy.c)
        target_compile_definitions(test_va_destroy PRIVATE __HIP_PLATFORM_AMD__=1)
        target_include_directories(
            test_va_destroy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes
                                    ${SURFACE_TEST_HIP_INCLUDE} ${SURFACE_TEST_VA_INCLUDE_DIRS})
        target_link_directories(test_va_destroy PRIVATE ${SURFACE_TEST_VA_LIBRARY_DIRS})
        target_link_libraries(test_va_destroy PRIVATE ${SURFACE_TEST_HIP_LIBRARY}
                                                      ${SURFACE_TEST_VA_LIBRARIES})
        target_compile_options(test_va_destroy PRIVATE -Wall -Wextra -Werror)
        add_test(NAME surface_va_destroy COMMAND test_va_destroy)
    endif()
endif()

# GNU/ELF link wrapping keeps allocation fault injection outside production.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND MAINSTREAM_SURFACE_ENABLE_HIP
   AND SURFACE_TEST_HIP_INCLUDE
   AND SURFACE_TEST_HIP_LIBRARY)
    add_executable(test_allocate_rollback test_allocate_rollback.c)
    target_link_libraries(test_allocate_rollback PRIVATE nvbufsurface)
    target_include_directories(test_allocate_rollback PRIVATE ${SURFACE_TEST_HIP_INCLUDE})
    target_compile_definitions(test_allocate_rollback PRIVATE __HIP_PLATFORM_AMD__=1)
    target_compile_options(test_allocate_rollback PRIVATE -Wall -Wextra -Werror)
    foreach(
        symbol
        calloc
        free
        posix_memalign
        hipGetDevice
        hipSetDevice
        hipMalloc
        hipMallocManaged
        hipFree
        hipHostRegister
        hipHostUnregister)
        target_link_options(test_allocate_rollback PRIVATE "-Wl,--wrap=${symbol}")
    endforeach()
    add_test(NAME surface_allocate_rollback COMMAND test_allocate_rollback)

    # Host-memory device surfaces when ROCm reports no device.
    add_executable(test_host_alias test_host_alias.c)
    target_link_libraries(test_host_alias PRIVATE nvbufsurface)
    target_include_directories(test_host_alias PRIVATE ${SURFACE_TEST_HIP_INCLUDE})
    target_compile_definitions(test_host_alias PRIVATE __HIP_PLATFORM_AMD__=1)
    target_compile_options(test_host_alias PRIVATE -Wall -Wextra -Werror)
    target_link_options(test_host_alias PRIVATE "-Wl,--wrap=hipGetDevice")
    add_test(NAME surface_host_alias COMMAND test_host_alias)
endif()

get_target_property(SURFACE_DEFINITIONS nvbufsurface COMPILE_DEFINITIONS)
if("MAINSTREAM_HAVE_HIP=1" IN_LIST SURFACE_DEFINITIONS)
    # Explicit AMD hardware test. It requires two HIP devices and does not skip.
    add_executable(test_map_cuda_contract test_map_cuda_contract.c)
    target_include_directories(
        test_map_cuda_contract PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/libs/surface
                                       ${SURFACE_TEST_HIP_INCLUDE})
    target_link_libraries(test_map_cuda_contract PRIVATE nvbufsurface ${SURFACE_TEST_HIP_LIBRARY})
    target_compile_definitions(test_map_cuda_contract PRIVATE __HIP_PLATFORM_AMD__=1)
    target_compile_options(test_map_cuda_contract PRIVATE -Wall -Wextra -Werror)
endif()
if("MAINSTREAM_HAVE_VA=1" IN_LIST SURFACE_DEFINITIONS)
    target_compile_definitions(test_allocate_contract PRIVATE HAVE_SURFACE_VA=1)
    target_compile_definitions(test_nvbufsurface PRIVATE HAVE_SURFACE_VA=1)
    target_compile_definitions(test_map_cuda_contract PRIVATE MAINSTREAM_HAVE_VA=1)
endif()

find_package(
    Python3
    COMPONENTS Interpreter
    QUIET)
if(Python3_Interpreter_FOUND AND CMAKE_NM)
    add_test(
        NAME surface_header_oracle
        COMMAND
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_symbols.py
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes/nvbufsurface.h
            $<TARGET_FILE:nvbufsurface> ${CMAKE_NM})
endif()

add_executable(test_surface_host_contract test_surface_host_contract.c)
target_link_libraries(test_surface_host_contract PRIVATE nvbufsurface)
target_compile_options(test_surface_host_contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME surface_host_contract COMMAND test_surface_host_contract)

if("MAINSTREAM_HAVE_VA=1" IN_LIST SURFACE_DEFINITIONS)
    # VA seam argument/status contract: the same results with or without a GPU, so the test name
    # avoids the hardware-group "va" token.
    add_executable(test_va_seam_contract test_va_seam_contract.c)
    target_include_directories(test_va_seam_contract
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/libs/surface)
    target_link_libraries(test_va_seam_contract PRIVATE nvbufsurface)
    target_compile_options(test_va_seam_contract PRIVATE -Wall -Wextra -Werror)
    add_test(NAME surface_backend_seam_contract COMMAND test_va_seam_contract)
endif()

add_executable(test_foreign_surface test_foreign_surface.c)
target_link_libraries(test_foreign_surface PRIVATE nvbufsurface)
target_compile_options(test_foreign_surface PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvbufsurface_foreign COMMAND test_foreign_surface)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(TARGET nvbufsurface PROPERTY POSITION_INDEPENDENT_CODE ON)
    add_library(surface_other_copy SHARED surface_other_copy.c)
    target_link_libraries(surface_other_copy PRIVATE nvbufsurface)
    target_link_options(surface_other_copy PRIVATE "-Wl,-Bsymbolic")
    add_executable(test_surface_cross_dso test_surface_cross_dso.c)
    target_link_libraries(test_surface_cross_dso PRIVATE nvbufsurface surface_other_copy)
    add_test(NAME nvbufsurface_cross_dso COMMAND test_surface_cross_dso)
endif()

if(SURFACE_TEST_HIP_INCLUDE
   AND SURFACE_TEST_HIP_LIBRARY
   AND MAINSTREAM_SURFACE_ENABLE_HIP)
    target_compile_definitions(test_foreign_surface PRIVATE HAVE_HIP=1 __HIP_PLATFORM_AMD__=1)
    target_include_directories(test_foreign_surface PRIVATE ${SURFACE_TEST_HIP_INCLUDE})
    target_link_libraries(test_foreign_surface PRIVATE ${SURFACE_TEST_HIP_LIBRARY})
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND "MAINSTREAM_HAVE_HIP=1" IN_LIST SURFACE_DEFINITIONS
   AND "MAINSTREAM_HAVE_VA=1" IN_LIST SURFACE_DEFINITIONS
   AND "MAINSTREAM_HAVE_EGL=1" IN_LIST SURFACE_DEFINITIONS
   AND TEST_EGL_FOUND
   AND TEST_GBM_FOUND
   AND SURFACE_TEST_VA_FOUND)
    add_executable(test_nvbufsurface_faults test_nvbufsurface_faults.c)
    target_link_libraries(
        test_nvbufsurface_faults
        PRIVATE nvbufsurface ${SURFACE_TEST_HIP_LIBRARY} ${SURFACE_TEST_VA_LIBRARIES}
                ${TEST_EGL_LIBRARIES} ${TEST_GBM_LIBRARIES})
    target_include_directories(
        test_nvbufsurface_faults
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes
                ${CMAKE_CURRENT_SOURCE_DIR}/../../../src/libs/surface ${SURFACE_TEST_HIP_INCLUDE}
                ${SURFACE_TEST_VA_INCLUDE_DIRS} ${TEST_EGL_INCLUDE_DIRS} ${TEST_GBM_INCLUDE_DIRS})
    target_link_directories(test_nvbufsurface_faults PRIVATE ${SURFACE_TEST_VA_LIBRARY_DIRS}
                            ${TEST_EGL_LIBRARY_DIRS} ${TEST_GBM_LIBRARY_DIRS})
    target_compile_definitions(
        test_nvbufsurface_faults PRIVATE MAINSTREAM_HAVE_HIP=1 MAINSTREAM_HAVE_VA=1
                                         MAINSTREAM_HAVE_EGL=1)
    target_compile_options(test_nvbufsurface_faults PRIVATE -Wall -Wextra -Werror)
    foreach(
        sym
        calloc
        realloc
        opendir
        readdir
        closedir
        open
        dup
        fstat
        mmap
        munmap
        ioctl
        hipGetDevice
        hipSetDevice
        hipDeviceGetPCIBusId
        hipMalloc
        hipMallocManaged
        hipFree
        hipHostRegister
        hipHostUnregister
        hipHostGetDevicePointer
        hipMemcpy
        hipDeviceSynchronize
        hipImportExternalMemory
        hipExternalMemoryGetMappedBuffer
        hipDestroyExternalMemory
        drmGetDevice
        drmFreeDevice
        vaGetDisplayDRM
        vaInitialize
        vaTerminate
        vaCreateSurfaces
        vaDestroySurfaces
        vaSyncSurface
        vaExportSurfaceHandle
        nv_va_surface_desc
        nv_va_surface_hip_acquire
        nv_va_surface_map_cpu
        nv_va_surface_sync_for_cpu
        nv_va_surface_sync_for_device
        nv_va_backend_create
        nv_va_surface_from_dmabuf
        gbm_create_device
        gbm_device_destroy
        eglGetProcAddress
        eglGetPlatformDisplay
        eglInitialize
        eglTerminate
        eglQueryString
        eglBindAPI
        eglChooseConfig
        eglCreateContext
        eglMakeCurrent
        eglGetError)
        target_link_options(test_nvbufsurface_faults PRIVATE "-Wl,--wrap=${sym}")
    endforeach()
    add_test(NAME nvbufsurface_faults COMMAND test_nvbufsurface_faults)
    set_tests_properties(nvbufsurface_faults PROPERTIES TIMEOUT 60)
endif()
