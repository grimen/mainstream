find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvdspostprocess STATIC gstnvdspostprocess.cpp postprocess_cfg.cpp
            postprocess_parse.cpp ../nvinfer/nvinfer_cluster.c)
target_include_directories(gstelements_nvdspostprocess PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                           PRIVATE ../nvinfer ../../infer/providers)
target_link_libraries(gstelements_nvdspostprocess PUBLIC PkgConfig::GST nvdsgst_meta nvds_meta
                      nvds_inferutils ${CMAKE_DL_LIBS})
target_compile_options(gstelements_nvdspostprocess PRIVATE -Wall -Wextra -Werror)
set_source_files_properties(postprocess_parse.cpp gstnvdspostprocess.cpp PROPERTIES COMPILE_OPTIONS
                            "-Wno-missing-field-initializers;-Wno-non-c-typedef-for-linkage")
set_target_properties(gstelements_nvdspostprocess PROPERTIES POSITION_INDEPENDENT_CODE ON
                      LINKER_LANGUAGE CXX CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

add_library(gstnvdspostprocess MODULE plugin.c)
target_link_libraries(gstnvdspostprocess PRIVATE gstelements_nvdspostprocess)
set_target_properties(gstnvdspostprocess PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
