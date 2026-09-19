# seam headers (frozen by A8): surface + inference provider interfaces
add_library(surface_headers INTERFACE)
target_include_directories(surface_headers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_library(provider_headers INTERFACE)
target_include_directories(provider_headers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../../infer)

# packet B1 — libnvbufsurface (host path always; VA+HIP when present)
add_library(nvbufsurface STATIC nvbufsurface.c)
target_include_directories(nvbufsurface PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nvbufsurface PRIVATE -Wall -Wextra -Werror)
find_package(Threads REQUIRED)
target_link_libraries(nvbufsurface PUBLIC surface_headers Threads::Threads)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(VA QUIET libva libva-drm)
    pkg_check_modules(DRM QUIET libdrm)
endif()
find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
find_library(HIP_LIBRARY amdhip64 HINTS /opt/rocm/lib)

if(VA_FOUND AND DRM_FOUND AND HIP_INCLUDE_DIR AND HIP_LIBRARY)
    message(STATUS "nvbufsurface: VA+HIP backend enabled")
    target_sources(nvbufsurface PRIVATE nvbufsurface_va.c)
    target_compile_definitions(nvbufsurface PRIVATE MAINSTREAM_HAVE_VA=1 __HIP_PLATFORM_AMD__=1)
    target_include_directories(nvbufsurface PRIVATE ${VA_INCLUDE_DIRS} ${DRM_INCLUDE_DIRS}
                                                   ${HIP_INCLUDE_DIR})
    target_link_directories(nvbufsurface PUBLIC ${VA_LIBRARY_DIRS} ${DRM_LIBRARY_DIRS})
    target_link_libraries(nvbufsurface PUBLIC ${VA_LIBRARIES} ${DRM_LIBRARIES} ${HIP_LIBRARY})
else()
    message(STATUS "nvbufsurface: host-only (no VA/HIP)")
endif()
