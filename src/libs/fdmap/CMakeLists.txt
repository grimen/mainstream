# packet fdmap — DMABUF fd ↔ NvBufSurface
add_library(nvbuf_fdmap STATIC nvbuf_fdmap.c)
target_include_directories(nvbuf_fdmap PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvbuf_fdmap PUBLIC nvbufsurface)
target_compile_options(nvbuf_fdmap PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvbuf_fdmap PROPERTIES POSITION_INDEPENDENT_CODE ON)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(VA QUIET libva libva-drm)
    pkg_check_modules(DRM QUIET libdrm)
endif()
find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
if(VA_FOUND AND DRM_FOUND AND HIP_INCLUDE_DIR)
    target_compile_definitions(nvbuf_fdmap PRIVATE MAINSTREAM_HAVE_VA=1)
    target_include_directories(nvbuf_fdmap PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../surface)
endif()
