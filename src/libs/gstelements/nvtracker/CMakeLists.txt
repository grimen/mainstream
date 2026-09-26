# nvtracker — NvMOT IOU/SORT/ByteTrack element (DS 9.1 names)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)

# MODULE needs PIC on the static NvMOT we default-link.
set_target_properties(nvmot_iou PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(gstelements_nvtracker STATIC gstnvtracker.cpp)
target_include_directories(gstelements_nvtracker PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvtracker PUBLIC PkgConfig::GST nvdsgst_meta nvmot_iou
                      nvdsgst_customevent Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(gstelements_nvtracker PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvtracker PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_STANDARD 17
                      CXX_STANDARD_REQUIRED ON)

add_library(gstnvtracker MODULE plugin.c)
target_link_libraries(gstnvtracker PRIVATE gstelements_nvtracker)
set_target_properties(gstnvtracker PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
