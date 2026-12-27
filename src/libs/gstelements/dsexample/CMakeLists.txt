# packet dsexample — DS 9.1 example transform; CPU identity + optional custom-lib.
# blur-objects=1 (full-frame=0) links OpenCV when opencv5 or OpenCV 4 is installed.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
pkg_check_modules(OPENCV5 QUIET opencv5)
if(OPENCV5_FOUND)
    set(DSEXAMPLE_OPENCV_INCLUDE_DIRS ${OPENCV5_INCLUDE_DIRS})
    set(DSEXAMPLE_OPENCV_LIBRARIES opencv_core opencv_imgproc)
else()
    # Ubuntu 24.04 ships OpenCV 4; its component packages carry no pkg-config file.
    find_path(OPENCV4_INCLUDE_DIR opencv2/imgproc.hpp PATH_SUFFIXES opencv4)
    find_library(OPENCV4_CORE_LIBRARY opencv_core)
    find_library(OPENCV4_IMGPROC_LIBRARY opencv_imgproc)
    if(OPENCV4_INCLUDE_DIR AND OPENCV4_CORE_LIBRARY AND OPENCV4_IMGPROC_LIBRARY)
        set(DSEXAMPLE_OPENCV_INCLUDE_DIRS ${OPENCV4_INCLUDE_DIR})
        set(DSEXAMPLE_OPENCV_LIBRARIES ${OPENCV4_IMGPROC_LIBRARY} ${OPENCV4_CORE_LIBRARY})
    endif()
endif()
add_library(gstelements_dsexample STATIC gstdsexample.c dsexample_blur.cpp dsexample_evidence.c)
target_include_directories(gstelements_dsexample PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_dsexample PUBLIC PkgConfig::GST nvdscustomlib nvds_meta nvdsgst_meta
                      nvbufsurface ${CMAKE_DL_LIBS})
target_compile_options(gstelements_dsexample PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_dsexample PROPERTIES POSITION_INDEPENDENT_CODE ON
                      LINKER_LANGUAGE CXX)
if(DSEXAMPLE_OPENCV_LIBRARIES)
    target_compile_definitions(gstelements_dsexample PUBLIC DSEXAMPLE_HAVE_OPENCV=1)
    target_include_directories(gstelements_dsexample PUBLIC ${DSEXAMPLE_OPENCV_INCLUDE_DIRS})
    target_link_libraries(gstelements_dsexample PUBLIC ${DSEXAMPLE_OPENCV_LIBRARIES})
endif()

add_library(gstdsexample MODULE plugin.c)
target_link_libraries(gstdsexample PRIVATE gstelements_dsexample)
set_target_properties(gstdsexample PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
