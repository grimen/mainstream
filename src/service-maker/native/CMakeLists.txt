# Portable native Service Maker library for the upstream C++ samples.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SM_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
# Pipeline::startRTSP serves the stream like deepstream-app's RTSP sink, and
# the tiler handler hands its window to a GstVideoOverlay renderer.
pkg_check_modules(SM_GST_RUNTIME REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0
                  gstreamer-video-1.0)
# The tiler X window is optional: without libX11 the handler logs and runs
# keyboard-only, as on a host with no X display.
pkg_check_modules(SM_X11 IMPORTED_TARGET x11)
find_package(yaml-cpp REQUIRED)

pkg_check_modules(SM_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
add_library(nvds_service_maker SHARED
            object.cpp element.cpp pipeline.cpp metadata.cpp source_config.cpp
            runtime.cpp buffer.cpp tensor.cpp data_handlers.cpp plugin_loader.cpp c2d_receiver.cpp
            # Cloud2DeviceReceiver runs the open cloud-to-device session.
            ${CMAKE_SOURCE_DIR}/apps/common/src/deepstream_c2d_msg.c
            ${CMAKE_SOURCE_DIR}/apps/common/src/deepstream_c2d_msg_util.c)
target_compile_features(nvds_service_maker PUBLIC cxx_std_17)
target_include_directories(nvds_service_maker PUBLIC
                           ${CMAKE_CURRENT_SOURCE_DIR}/../includes
                           ${CMAKE_SOURCE_DIR}/../includes)
# PerfMonitor::print takes the reference app's NvDsAppPerfStruct.
target_include_directories(nvds_service_maker PRIVATE ${CMAKE_SOURCE_DIR}/apps/common/includes)
target_link_libraries(nvds_service_maker PUBLIC PkgConfig::SM_GST yaml-cpp::yaml-cpp
                      nvdsgst_meta nvds_meta nvbufsurface)
target_link_libraries(nvds_service_maker PRIVATE PkgConfig::SM_GST_RUNTIME PkgConfig::SM_JSON
                      gst_helper nvds_msgbroker gstelements_nvdssr ${CMAKE_DL_LIBS})
# VideoBuffer releases device frames handed to it with the HIP runtime that
# backs NvBufSurface device memory.
if(HIP_INCLUDE_DIR AND HIP_LIBRARY)
    target_compile_definitions(nvds_service_maker PRIVATE SERVICE_MAKER_HAVE_HIP
                               __HIP_PLATFORM_AMD__=1)
    target_include_directories(nvds_service_maker PRIVATE ${HIP_INCLUDE_DIR})
    target_link_libraries(nvds_service_maker PRIVATE ${HIP_LIBRARY})
endif()
if(SM_X11_FOUND)
    target_link_libraries(nvds_service_maker PRIVATE PkgConfig::SM_X11)
    target_compile_definitions(nvds_service_maker PRIVATE NVDS_SERVICE_MAKER_X11)
endif()
set(NVDS_SERVICE_MAKER_X11 ${SM_X11_FOUND} CACHE INTERNAL "service maker built with X11")
set(NVDS_SERVICE_MAKER_X11_INCLUDE_DIRS "${SM_X11_INCLUDE_DIRS}" CACHE INTERNAL "")
set_target_properties(nvds_service_maker PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# The upstream package config imports this archive even for apps that do not
# reference a utility symbol. Native utility implementations live in the shared
# library; the archive retains the upstream package's two-library layout.
add_library(nvds_service_maker_utils STATIC utils.cpp)
set_target_properties(nvds_service_maker_utils PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

install(TARGETS nvds_service_maker nvds_service_maker_utils
        LIBRARY DESTINATION lib COMPONENT service-maker
        ARCHIVE DESTINATION lib COMPONENT service-maker)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../includes/
        DESTINATION src/service-maker/includes COMPONENT service-maker)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/../includes/
        DESTINATION includes COMPONENT service-maker)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../cmake/nvds_service_makerConfig.cmake
        DESTINATION src/service-maker/cmake COMPONENT service-maker)
include(${CMAKE_CURRENT_SOURCE_DIR}/modules.cmake)
