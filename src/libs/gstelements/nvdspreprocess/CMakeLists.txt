find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvdspreprocess STATIC gstnvdspreprocess.cpp preprocess_cfg.cpp
            preprocess_tensor.cpp preprocess_sequence.cpp custom_preprocess.cpp)
set_source_files_properties(preprocess_sequence.cpp PROPERTIES COMPILE_FLAGS
    "-I${CMAKE_CURRENT_SOURCE_DIR}/cuda_shim -I${CMAKE_CURRENT_SOURCE_DIR}/../../../gst-plugins/gst-nvdspreprocess/include -Wno-non-c-typedef-for-linkage")
target_include_directories(gstelements_nvdspreprocess PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvdspreprocess PUBLIC PkgConfig::GST nvdsgst_meta nvds_meta
                                                     nvbufsurface nvds_roi_gather ${CMAKE_DL_LIBS})
target_compile_options(gstelements_nvdspreprocess PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvdspreprocess PROPERTIES POSITION_INDEPENDENT_CODE ON
                      LINKER_LANGUAGE CXX CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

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
    set_source_files_properties(preprocess_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(gstelements_nvdspreprocess_hip OBJECT preprocess_hip.cu)
    target_include_directories(gstelements_nvdspreprocess_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(gstelements_nvdspreprocess_hip PRIVATE hip::device)
    target_compile_options(gstelements_nvdspreprocess_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(gstelements_nvdspreprocess_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(gstelements_nvdspreprocess PRIVATE $<TARGET_OBJECTS:gstelements_nvdspreprocess_hip>)
    target_compile_definitions(gstelements_nvdspreprocess PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(gstelements_nvdspreprocess PUBLIC hip::host)
    set_target_properties(gstelements_nvdspreprocess PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

# Stock preprocess configs dlopen this basename from the NVIDIA install path.
# The open stand-in exports initLib, CustomAsyncTransformation, and
# CustomTensorPreparation. Placed on GST_PLUGIN_PATH so that path still works
# when /opt/nvidia is not installed.
add_library(custom2d_preprocess MODULE
            ${CMAKE_SOURCE_DIR}/../tests/apps/roi_preprocess/libcustom2d_preprocess.c)
target_include_directories(custom2d_preprocess PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(custom2d_preprocess PRIVATE -Wall -Wextra -Werror)
set_target_properties(custom2d_preprocess PROPERTIES
                      PREFIX ""
                      OUTPUT_NAME "libcustom2d_preprocess"
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)

add_library(gstnvdspreprocess MODULE plugin.c)
target_link_libraries(gstnvdspreprocess PRIVATE gstelements_nvdspreprocess)
set_target_properties(gstnvdspreprocess PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET gstelements_nvdspreprocess_hip)
    set_target_properties(gstnvdspreprocess PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
