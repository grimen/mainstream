# nvinferserver — native MIGraphX InferenceProvider by default (dlopen libmigraphx_c). ORT+MIGraphX
# is an explicit dlopen path. Do not link libmigraphx_c or libonnxruntime. Not TensorRT.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(
    gstelements_nvinferserver STATIC
    gstnvinferserver.c
    nvinferserver_cfg.c
    nvinferserver_engine.c
    nvinferserver_triton.c
    nvinferserver_ort.c
    nvinferserver_ensemble.cpp
    ensemble_join.cpp
    nvinferserver_yolo.cpp)
target_include_directories(
    gstelements_nvinferserver
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${CMAKE_SOURCE_DIR}/../includes/nvdsinferserver
            ${CMAKE_SOURCE_DIR}/../tests/apps/triton_ensemble/triton_shim)
target_link_libraries(gstelements_nvinferserver PUBLIC PkgConfig::GST nvdsgst_meta nvds_meta
                                                       provider_migraphx stdc++ ${CMAKE_DL_LIBS})
target_compile_features(gstelements_nvinferserver PRIVATE cxx_std_17)
target_compile_options(gstelements_nvinferserver PRIVATE -Wall -Wextra -Werror)
# Frozen nvdsinfer.h default member initializers trip -Werror in this TU only.
set_source_files_properties(
    nvinferserver_ensemble.cpp nvinferserver_yolo.cpp
    PROPERTIES
        COMPILE_OPTIONS
        "-Wno-error=missing-field-initializers;$<$<CXX_COMPILER_ID:Clang>:-Wno-error=non-c-typedef-for-linkage>"
)
set_target_properties(gstelements_nvinferserver PROPERTIES POSITION_INDEPENDENT_CODE ON
                                                           LINKER_LANGUAGE CXX)

pkg_check_modules(CURL QUIET IMPORTED_TARGET libcurl)
if(CURL_FOUND)
    target_compile_definitions(gstelements_nvinferserver PUBLIC MAINSTREAM_HAVE_CURL=1)
    target_link_libraries(gstelements_nvinferserver PUBLIC PkgConfig::CURL)
endif()

add_library(gstnvinferserver MODULE plugin.c)
target_link_libraries(gstnvinferserver PRIVATE gstelements_nvinferserver)
set_target_properties(
    gstnvinferserver
    PROPERTIES PREFIX ""
               LINKER_LANGUAGE CXX
               LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
