# packet #210 — portable nvImageCodec (turbojpeg / VA jpeg; not CUDA nvJPEG)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

set(_nvc_shim "${CMAKE_SOURCE_DIR}/bindings/nvimgcodec/_shim")

add_library(nvimgcodec STATIC nvimgcodec.c)
add_library(nvimgcodec_shared SHARED nvimgcodec.c)
set_target_properties(nvimgcodec PROPERTIES POSITION_INDEPENDENT_CODE ON)
set_target_properties(nvimgcodec_shared PROPERTIES
                      OUTPUT_NAME nvimgcodec
                      POSITION_INDEPENDENT_CODE ON
                      LIBRARY_OUTPUT_DIRECTORY ${_nvc_shim}
                      LIBRARY_OUTPUT_DIRECTORY_DEBUG ${_nvc_shim}
                      LIBRARY_OUTPUT_DIRECTORY_RELEASE ${_nvc_shim})

foreach(_nvc nvimgcodec nvimgcodec_shared)
    target_include_directories(${_nvc} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${_nvc} PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(${_nvc} PUBLIC Threads::Threads)
endforeach()

pkg_check_modules(TURBOJPEG QUIET libturbojpeg)
if(TURBOJPEG_FOUND)
    message(STATUS "nvimgcodec: turbojpeg enabled (${TURBOJPEG_VERSION})")
    foreach(_nvc nvimgcodec nvimgcodec_shared)
        target_compile_definitions(${_nvc} PRIVATE MAINSTREAM_HAVE_TURBOJPEG=1)
        target_include_directories(${_nvc} PRIVATE ${TURBOJPEG_INCLUDE_DIRS})
        target_link_directories(${_nvc} PUBLIC ${TURBOJPEG_LIBRARY_DIRS})
        target_link_libraries(${_nvc} PUBLIC ${TURBOJPEG_LIBRARIES})
    endforeach()
else()
    message(STATUS "nvimgcodec: turbojpeg not found; GST JPEG fallback if present")
endif()

pkg_check_modules(TIFF QUIET libtiff-4)
if(TIFF_FOUND)
    message(STATUS "nvimgcodec: libtiff enabled (${TIFF_VERSION})")
    foreach(_nvc nvimgcodec nvimgcodec_shared)
        target_compile_definitions(${_nvc} PRIVATE MAINSTREAM_HAVE_TIFF=1)
        target_include_directories(${_nvc} PRIVATE ${TIFF_INCLUDE_DIRS})
        target_link_directories(${_nvc} PUBLIC ${TIFF_LIBRARY_DIRS})
        target_link_libraries(${_nvc} PUBLIC ${TIFF_LIBRARIES})
    endforeach()
endif()

pkg_check_modules(GSTAPP QUIET IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0)
if(GSTAPP_FOUND)
    message(STATUS "nvimgcodec: GStreamer JPEG fallback enabled")
    foreach(_nvc nvimgcodec nvimgcodec_shared)
        target_compile_definitions(${_nvc} PRIVATE MAINSTREAM_HAVE_GST_JPEG=1)
        target_link_libraries(${_nvc} PUBLIC PkgConfig::GSTAPP)
    endforeach()
else()
    message(STATUS "nvimgcodec: no gstreamer-app; GST JPEG fallback off")
endif()
