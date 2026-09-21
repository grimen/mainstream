# nvdsxfer — HIP peer / D2D NvBufSurface copy (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvdsxfer STATIC gstnvdsxfer.c xfer_copy.c)
target_include_directories(gstelements_nvdsxfer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvdsxfer PUBLIC PkgConfig::GST nvbufsurface)
target_compile_options(gstelements_nvdsxfer PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvdsxfer PROPERTIES POSITION_INDEPENDENT_CODE ON)

find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
find_library(HIP_LIBRARY amdhip64 HINTS /opt/rocm/lib)
if(HIP_INCLUDE_DIR AND HIP_LIBRARY)
    message(STATUS "nvdsxfer: HIP peer/D2D enabled")
    target_compile_definitions(gstelements_nvdsxfer PRIVATE MAINSTREAM_HAVE_HIP=1
                             __HIP_PLATFORM_AMD__=1)
    target_include_directories(gstelements_nvdsxfer PRIVATE ${HIP_INCLUDE_DIR})
    target_link_libraries(gstelements_nvdsxfer PUBLIC ${HIP_LIBRARY})
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(gstelements_nvdsxfer PROPERTIES
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_library(gstnvdsxfer MODULE plugin.c)
target_link_libraries(gstnvdsxfer PRIVATE gstelements_nvdsxfer)
set_target_properties(gstnvdsxfer PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
