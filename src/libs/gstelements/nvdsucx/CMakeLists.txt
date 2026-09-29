# nvdsucx — OSS libucx wrap + host TCP fallback (DS 9.1 names)
find_package(PkgConfig REQUIRED)
pkg_check_modules(
    GST
    REQUIRED
    IMPORTED_TARGET
    gstreamer-1.0
    gstreamer-base-1.0
    gstreamer-video-1.0
    gio-2.0)
add_library(gstelements_nvdsucx STATIC gstnvdsucx.c ucx_io.c)
target_include_directories(gstelements_nvdsucx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvdsucx PUBLIC PkgConfig::GST gstelements_metautils nvbufsurface)
target_compile_options(gstelements_nvdsucx PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvdsucx PROPERTIES POSITION_INDEPENDENT_CODE ON)

pkg_check_modules(UCX QUIET ucx)
if(UCX_FOUND)
    message(STATUS "nvdsucx: OSS UCX enabled (${UCX_VERSION})")
    target_compile_definitions(gstelements_nvdsucx PRIVATE MAINSTREAM_HAVE_UCX=1)
    target_include_directories(gstelements_nvdsucx PRIVATE ${UCX_INCLUDE_DIRS})
    target_link_directories(gstelements_nvdsucx PUBLIC ${UCX_LIBRARY_DIRS})
    target_link_libraries(gstelements_nvdsucx PUBLIC ${UCX_LIBRARIES})
else()
    message(STATUS "nvdsucx: UCX not found (pkg-config ucx); host TCP fallback, live SKIP")
endif()

add_library(gstnvdsucx MODULE plugin.c)
target_link_libraries(gstnvdsucx PRIVATE gstelements_nvdsucx)
set_target_properties(gstnvdsucx PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY
                                                      ${CMAKE_BINARY_DIR}/gst-plugins)
