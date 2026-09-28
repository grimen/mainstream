find_package(PkgConfig REQUIRED)
pkg_check_modules(GST_AUDIO_INFER REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
add_library(gstelements_nvinferaudio STATIC gstnvinferaudio.c audio_mel.c audio_classifier_meta.c audio_window.c)
target_include_directories(gstelements_nvinferaudio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvinferaudio PUBLIC PkgConfig::GST_AUDIO_INFER
    gstelements_nvinfer gstelements_nvinferserver nvdsgst_meta nvds_meta provider_migraphx m)
target_compile_options(gstelements_nvinferaudio PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvinferaudio PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(gstnvinferaudio MODULE plugin.c)
target_link_libraries(gstnvinferaudio PRIVATE gstelements_nvinferaudio)
set_target_properties(gstnvinferaudio PROPERTIES PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
