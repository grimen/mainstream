# packet nvvideotestsrc — HIP NVMM patterns + videotestsrc-like host fallback
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvvideotestsrc STATIC gstnvvideotestsrc.c patterns.c patterns_hip.c)
target_include_directories(gstelements_nvvideotestsrc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvvideotestsrc PUBLIC PkgConfig::GST nvbufsurface)
target_compile_options(gstelements_nvvideotestsrc PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvvideotestsrc PROPERTIES POSITION_INDEPENDENT_CODE ON)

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
    set_source_files_properties(patterns_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(gstelements_nvvideotestsrc_hip OBJECT patterns_hip.cu)
    target_include_directories(gstelements_nvvideotestsrc_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_SOURCE_DIR}/../includes
                               ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
    target_link_libraries(gstelements_nvvideotestsrc_hip PRIVATE hip::device PkgConfig::GST
                          nvbufsurface)
    target_compile_options(gstelements_nvvideotestsrc_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(gstelements_nvvideotestsrc_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(gstelements_nvvideotestsrc
                   PRIVATE $<TARGET_OBJECTS:gstelements_nvvideotestsrc_hip>)
    target_compile_definitions(gstelements_nvvideotestsrc PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(gstelements_nvvideotestsrc PUBLIC hip::host)
    set_target_properties(gstelements_nvvideotestsrc PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    pkg_check_modules(VA QUIET libva libva-drm)
    if(VA_FOUND)
        target_compile_definitions(gstelements_nvvideotestsrc_hip PRIVATE MAINSTREAM_HAVE_VA=1)
        target_include_directories(gstelements_nvvideotestsrc_hip PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
    endif()
endif()

add_library(gstnvvideotestsrc MODULE plugin.c)
target_link_libraries(gstnvvideotestsrc PRIVATE gstelements_nvvideotestsrc)
set_target_properties(gstnvvideotestsrc PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET gstelements_nvvideotestsrc_hip)
    set_target_properties(gstnvvideotestsrc PROPERTIES HIP_ARCHITECTURES
                          "${CMAKE_HIP_ARCHITECTURES}")
endif()
