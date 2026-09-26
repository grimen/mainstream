# packet B3 / mux-hip-compose — nvstreammux / nvstreamdemux
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
pkg_check_modules(YAML REQUIRED IMPORTED_TARGET yaml-cpp)
add_library(gstelements_mux STATIC gstnvstreammux.c gstnvstreamdemux.c mux_audio_meta.c mux_blit.c
                                   mux_hip.c)
target_include_directories(gstelements_mux PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_mux PUBLIC PkgConfig::GST PkgConfig::YAML nvds_meta nvdsgst_meta gst_helper
                                             nvbufsurface)
target_compile_options(gstelements_mux PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_mux PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Forked MuxConfigParser.cpp as-is (no NVIDIA edits). Wrapper is mux_config.cpp.
add_library(gstelements_mux_cfgparser OBJECT mux_config.cpp
            ${CMAKE_SOURCE_DIR}/utils/nvstreammux/MuxConfigParser.cpp)
target_include_directories(gstelements_mux_cfgparser PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_SOURCE_DIR}/utils/nvstreammux/include
                           ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(gstelements_mux_cfgparser PRIVATE PkgConfig::GST PkgConfig::YAML)
set_target_properties(gstelements_mux_cfgparser PROPERTIES POSITION_INDEPENDENT_CODE ON
                      CXX_STANDARD 17)
target_compile_options(gstelements_mux_cfgparser PRIVATE -Wno-unused-parameter
                       -Wno-error)
target_sources(gstelements_mux PRIVATE $<TARGET_OBJECTS:gstelements_mux_cfgparser>)
set_target_properties(gstelements_mux PROPERTIES LINKER_LANGUAGE CXX)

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
    set_source_files_properties(mux_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(gstelements_mux_hip OBJECT mux_hip.cu)
    target_include_directories(gstelements_mux_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_SOURCE_DIR}/../includes
                               ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
    target_link_libraries(gstelements_mux_hip PRIVATE hip::device PkgConfig::GST)
    target_compile_options(gstelements_mux_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(gstelements_mux_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(gstelements_mux PRIVATE $<TARGET_OBJECTS:gstelements_mux_hip>)
    target_compile_definitions(gstelements_mux PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(gstelements_mux PUBLIC hip::host)
    set_target_properties(gstelements_mux PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    pkg_check_modules(VA QUIET libva libva-drm)
    if(VA_FOUND)
        target_compile_definitions(gstelements_mux_hip PRIVATE MAINSTREAM_HAVE_VA=1)
        target_include_directories(gstelements_mux_hip PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
    endif()
    set(MAINSTREAM_MUX_HAVE_HIP 1 PARENT_SCOPE)
endif()

add_library(gstnvmultistream MODULE plugin.c)
target_link_libraries(gstnvmultistream PRIVATE gstelements_mux)
set_target_properties(gstnvmultistream PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET gstelements_mux_hip)
    set_target_properties(gstnvmultistream PROPERTIES
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
