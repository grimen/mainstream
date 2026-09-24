find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvdsanalytics STATIC gstnvdsanalytics.cpp)
target_include_directories(gstelements_nvdsanalytics PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvdsanalytics PUBLIC PkgConfig::GST nvds_analytics nvdsgst_meta
                      nvds_meta nvdsgst_customevent)
target_compile_options(gstelements_nvdsanalytics PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvdsanalytics PROPERTIES POSITION_INDEPENDENT_CODE ON
                      CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

add_library(gstnvdsanalytics MODULE plugin.c)
target_link_libraries(gstnvdsanalytics PRIVATE gstelements_nvdsanalytics)
set_target_properties(gstnvdsanalytics PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
