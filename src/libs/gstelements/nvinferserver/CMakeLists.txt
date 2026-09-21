# nvinferserver — ORT if pkg-config finds it, else MIGraphX InferenceProvider
# (dlopen libmigraphx_c). Do not link libmigraphx_c. Not TensorRT.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0)
add_library(gstelements_nvinferserver STATIC gstnvinferserver.c nvinferserver_cfg.c
            nvinferserver_engine.c nvinferserver_triton.c nvinferserver_ort.c)
target_include_directories(gstelements_nvinferserver PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gstelements_nvinferserver PUBLIC PkgConfig::GST nvdsgst_meta nvds_meta
                                                 provider_migraphx ${CMAKE_DL_LIBS})
target_compile_options(gstelements_nvinferserver PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_nvinferserver PROPERTIES POSITION_INDEPENDENT_CODE ON)

pkg_check_modules(ORT QUIET libonnxruntime)
if(NOT ORT_FOUND)
    pkg_check_modules(ORT QUIET onnxruntime)
endif()
if(ORT_FOUND)
    target_compile_definitions(gstelements_nvinferserver PUBLIC MAINSTREAM_HAVE_ORT=1)
    target_include_directories(gstelements_nvinferserver PUBLIC ${ORT_INCLUDE_DIRS})
    target_link_libraries(gstelements_nvinferserver PUBLIC ${ORT_LIBRARIES})
endif()

pkg_check_modules(CURL QUIET IMPORTED_TARGET libcurl)
if(CURL_FOUND)
    target_compile_definitions(gstelements_nvinferserver PUBLIC MAINSTREAM_HAVE_CURL=1)
    target_link_libraries(gstelements_nvinferserver PUBLIC PkgConfig::CURL)
endif()

add_library(gstnvinferserver MODULE plugin.c)
target_link_libraries(gstnvinferserver PRIVATE gstelements_nvinferserver)
set_target_properties(gstnvinferserver PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
