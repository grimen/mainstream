# packet nvdsvideotemplate — custom-lib GstBaseTransform + identity .so + optional HIP fill
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)

add_library(nvdscustomlib STATIC customlib.c customlib_cxx.cpp)
target_include_directories(nvdscustomlib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_SOURCE_DIR}/gst-plugins/gst-nvdsvideotemplate/includes)
target_link_libraries(nvdscustomlib PUBLIC PkgConfig::GST ${CMAKE_DL_LIBS} stdc++)
target_compile_options(nvdscustomlib PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdscustomlib PROPERTIES POSITION_INDEPENDENT_CODE ON LINKER_LANGUAGE CXX)

add_library(nvdscustom_identity MODULE customlib_identity.c)
target_include_directories(nvdscustom_identity PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nvdscustom_identity PRIVATE PkgConfig::GST)
target_compile_options(nvdscustom_identity PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdscustom_identity PROPERTIES
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)

add_library(gstelements_videotemplate STATIC gstnvdsvideotemplate.c videotemplate_hip.c)
target_include_directories(gstelements_videotemplate PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_videotemplate PUBLIC PkgConfig::GST nvdscustomlib nvbufsurface)
target_compile_options(gstelements_videotemplate PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_videotemplate PROPERTIES POSITION_INDEPENDENT_CODE ON
                      LINKER_LANGUAGE CXX)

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
    set_source_files_properties(videotemplate_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(gstelements_videotemplate_hip OBJECT videotemplate_hip.cu)
    target_include_directories(gstelements_videotemplate_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_SOURCE_DIR}/../includes)
    target_link_libraries(gstelements_videotemplate_hip PRIVATE hip::device PkgConfig::GST
                          nvbufsurface)
    target_compile_options(gstelements_videotemplate_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(gstelements_videotemplate_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(gstelements_videotemplate
                   PRIVATE $<TARGET_OBJECTS:gstelements_videotemplate_hip>)
    target_compile_definitions(gstelements_videotemplate PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(gstelements_videotemplate PUBLIC hip::host)
    set_target_properties(gstelements_videotemplate PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_library(gstnvdsvideotemplate MODULE plugin.c)
target_link_libraries(gstnvdsvideotemplate PRIVATE gstelements_videotemplate)
set_target_properties(gstnvdsvideotemplate PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET gstelements_videotemplate_hip)
    set_target_properties(gstnvdsvideotemplate PROPERTIES HIP_ARCHITECTURES
                          "${CMAKE_HIP_ARCHITECTURES}")
endif()
