# packet dsexample — DS 9.1 example transform; CPU identity + optional custom-lib.
# blur-objects=1 (full-frame=0) links OpenCV when opencv5 is installed.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
pkg_check_modules(OPENCV5 QUIET opencv5)
add_library(gstelements_dsexample STATIC gstdsexample.c dsexample_blur.cpp dsexample_evidence.c)
target_include_directories(gstelements_dsexample PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_dsexample PUBLIC PkgConfig::GST nvdscustomlib nvds_meta nvdsgst_meta
                      nvbufsurface ${CMAKE_DL_LIBS})
target_compile_options(gstelements_dsexample PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_dsexample PROPERTIES POSITION_INDEPENDENT_CODE ON
                      LINKER_LANGUAGE CXX)
if(OPENCV5_FOUND)
    target_compile_definitions(gstelements_dsexample PUBLIC DSEXAMPLE_HAVE_OPENCV=1)
    target_include_directories(gstelements_dsexample PRIVATE ${OPENCV5_INCLUDE_DIRS})
    target_link_libraries(gstelements_dsexample PUBLIC opencv_core opencv_imgproc)
endif()

add_library(gstdsexample MODULE plugin.c)
target_link_libraries(gstdsexample PRIVATE gstelements_dsexample)
set_target_properties(gstdsexample PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
