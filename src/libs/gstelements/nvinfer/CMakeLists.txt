# nvinfer — MIGraphX backend (DS 9.1 names). dlopen libmigraphx_c via A4; do not link it.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvinfer STATIC gstnvinfer.c nvinfer_cfg.c nvinfer_engine.c
            nvinfer_cluster.c)
target_include_directories(gstelements_nvinfer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvinfer PUBLIC PkgConfig::GST nvdsgst_meta nvds_meta
                                                 provider_migraphx nvds_roi_gather nvbufsurface
                                                 nvds_inferutils m)
target_compile_options(gstelements_nvinfer PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvinfer PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstnvinfer MODULE plugin.c)
target_link_libraries(gstnvinfer PRIVATE gstelements_nvinfer)
set_target_properties(gstnvinfer PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET nvds_roi_gather_hip)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(gstelements_nvinfer gstnvinfer PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
