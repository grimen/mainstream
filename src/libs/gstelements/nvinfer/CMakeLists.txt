# nvinfer — MIGraphX backend (DS 9.1 names). dlopen libmigraphx_c via A4; do not link it.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
pkg_check_modules(YAMLCPP REQUIRED IMPORTED_TARGET yaml-cpp)
add_library(gstelements_nvinfer STATIC gstnvinfer.c nvinfer_cfg.c nvinfer_cfg_yaml.cpp nvinfer_engine.c
            nvinfer_overlap.c nvinfer_cluster.c nvinfer_custom_parser.cpp nvinfer_plugin.cpp
            preprocess_meta_bridge.cpp nvinfer_yolo_gpu.c)
target_include_directories(gstelements_nvinfer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(gstelements_nvinfer PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../tools/yolo_deepstream/deepstream_yolo/nvdsinfer_custom_impl_Yolo")
target_link_libraries(gstelements_nvinfer PUBLIC PkgConfig::GST PkgConfig::YAMLCPP nvdsgst_meta nvds_meta
                                                 provider_migraphx nvds_roi_gather nvbufsurface
                                                 nvds_inferutils nvdsgst_customevent m
                                                 ${CMAKE_DL_LIBS} stdc++)
target_compile_options(gstelements_nvinfer PRIVATE -Wall -Wextra -Werror)
get_target_property(surface_definitions nvbufsurface COMPILE_DEFINITIONS)
if("MAINSTREAM_HAVE_VA=1" IN_LIST surface_definitions)
    target_compile_definitions(gstelements_nvinfer PRIVATE MAINSTREAM_HAVE_VA=1)
    target_include_directories(gstelements_nvinfer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
endif()

set_source_files_properties(nvinfer_custom_parser.cpp nvinfer_plugin.cpp PROPERTIES COMPILE_OPTIONS
                            "-Wno-missing-field-initializers;-Wno-non-c-typedef-for-linkage")
set_target_properties(gstelements_nvinfer PROPERTIES POSITION_INDEPENDENT_CODE ON
                      LINKER_LANGUAGE CXX CXX_STANDARD 17)

if(NOT CMAKE_HIP_COMPILER AND EXISTS /opt/rocm/lib/llvm/bin/clang++)
    set(CMAKE_HIP_COMPILER /opt/rocm/lib/llvm/bin/clang++)
endif()
include(CheckLanguage)
check_language(HIP)
if(CMAKE_HIP_COMPILER)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    enable_language(HIP)
    list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
    find_package(hip REQUIRED)
    set_source_files_properties(nvinfer_preproc_hip.cu nvinfer_yolo_gpu.cu PROPERTIES LANGUAGE HIP)
    set_source_files_properties(nvinfer_yolo_gpu.cu PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
    add_library(gstelements_nvinfer_hip OBJECT nvinfer_preproc_hip.cu nvinfer_yolo_gpu.cu)
    target_include_directories(gstelements_nvinfer_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
        "${CMAKE_CURRENT_SOURCE_DIR}/../../infer/providers")
    target_link_libraries(gstelements_nvinfer_hip PRIVATE hip::device)
    target_compile_options(gstelements_nvinfer_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(gstelements_nvinfer_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(gstelements_nvinfer PRIVATE $<TARGET_OBJECTS:gstelements_nvinfer_hip>)
    target_compile_definitions(gstelements_nvinfer PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(gstelements_nvinfer PUBLIC hip::host)
    set_target_properties(gstelements_nvinfer PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_library(gstnvinfer MODULE plugin.c)
target_link_libraries(gstnvinfer PRIVATE gstelements_nvinfer)
set_target_properties(gstnvinfer PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET gstelements_nvinfer_hip)
    set_target_properties(gstnvinfer PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
elseif(TARGET nvds_roi_gather_hip)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(gstelements_nvinfer gstnvinfer PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
