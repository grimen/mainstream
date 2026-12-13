# packet nvmultistreamtiler — batched HIP compositor + host blit fallback
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_tiler STATIC gstnvmultistreamtiler.c tiler_blit.c tiler_hip.c
                                     tiler_output.c)
target_include_directories(gstelements_tiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
target_link_libraries(gstelements_tiler PUBLIC PkgConfig::GST nvds_meta nvdsgst_meta nvbufsurface)
target_compile_options(gstelements_tiler PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_tiler PROPERTIES POSITION_INDEPENDENT_CODE ON)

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
    set_source_files_properties(tiler_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(gstelements_tiler_hip OBJECT tiler_hip.cu)
    target_include_directories(gstelements_tiler_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_SOURCE_DIR}/../includes
                               ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
    target_link_libraries(gstelements_tiler_hip PRIVATE hip::device PkgConfig::GST)
    target_compile_options(gstelements_tiler_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(gstelements_tiler_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(gstelements_tiler PRIVATE $<TARGET_OBJECTS:gstelements_tiler_hip>)
    target_compile_definitions(gstelements_tiler PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(gstelements_tiler PUBLIC hip::host)
    set_target_properties(gstelements_tiler PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    pkg_check_modules(VA QUIET libva libva-drm)
    if(VA_FOUND)
        target_compile_definitions(gstelements_tiler_hip PRIVATE MAINSTREAM_HAVE_VA=1)
        target_include_directories(gstelements_tiler_hip PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../../surface)
    endif()
endif()

add_library(gstnvmultistreamtiler MODULE plugin.c)
target_link_libraries(gstnvmultistreamtiler PRIVATE gstelements_tiler)
set_target_properties(gstnvmultistreamtiler PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET gstelements_tiler_hip)
    set_target_properties(gstnvmultistreamtiler PROPERTIES
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
