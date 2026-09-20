# packet B6 — nvdsosd (+ GPU path when A3 HIP kernels exist)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_osd STATIC gstnvdsosd.c)
target_include_directories(gstelements_osd PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_osd PUBLIC PkgConfig::GST nvdsgst_meta)
target_compile_options(gstelements_osd PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_osd PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(TARGET nvll_osd_hip_kernels)
    list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
    find_package(hip REQUIRED)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    target_sources(gstelements_osd PRIVATE osd_gpu.cpp $<TARGET_OBJECTS:nvll_osd_hip_kernels>)
    target_include_directories(gstelements_osd PRIVATE
        ${CMAKE_SOURCE_DIR}/utils/nvll_osd_hip/cuda)
    target_compile_definitions(gstelements_osd PUBLIC HAVE_NVLL_OSD_HIP=1)
    target_link_libraries(gstelements_osd PUBLIC hip::host)
    set_target_properties(gstelements_osd PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_library(gstnvdsosd MODULE plugin.c)
target_link_libraries(gstnvdsosd PRIVATE gstelements_osd)
set_target_properties(gstnvdsosd PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET nvll_osd_hip_kernels)
    set_target_properties(gstnvdsosd PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
