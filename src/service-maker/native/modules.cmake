# The open Service Maker modules (src/service-maker/sources/modules), built
# from their unmodified sources as the plugin files CommonFactory loads.
# Each module is lib<name>.so, the name its DS_CUSTOM_PLUGIN_DEFINE gives,
# so GStreamer finds its gst_plugin_<name>_get_desc. Modules sit in
# service-maker/modules next to the library in the build tree and in
# <prefix>/service-maker/modules when installed, the layout of the
# DeepStream package (src/service-maker/README.md).
set(SM_MODULE_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../sources/modules)
set(SM_MODULE_DIR ${CMAKE_BINARY_DIR}/service-maker/modules)

function(sm_module name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS;INCLUDES" ${ARGN})
    add_library(${name} SHARED ${SM_MODULE_SOURCES}/${name}/${name}.cpp ${ARG_SOURCES})
    target_include_directories(${name} PRIVATE ${SM_MODULE_SOURCES}/${name} ${ARG_INCLUDES})
    target_link_libraries(${name} PRIVATE nvds_service_maker nvds_service_maker_utils
                          ${ARG_LIBS})
    # The module sources are upstream code: build them as they are.
    target_compile_options(${name} PRIVATE -w)
    target_link_options(${name} PRIVATE -Wl,--no-undefined)
    set_target_properties(${name} PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${SM_MODULE_DIR})
    install(TARGETS ${name} LIBRARY DESTINATION service-maker/modules COMPONENT service-maker)
endfunction()

sm_module(measure_fps_probe)
sm_module(measure_latency_probe)
sm_module(sample_video_probe)
sm_module(kitti_dump_probe)
sm_module(add_message_meta_probe)
sm_module(sample_signal_handler)
sm_module(smart_recording_signal)
sm_module(smart_recording_action)
sm_module(sample_video_receiver)
# NvDsInferParseCustomResnet and the DBSCAN clusterer come from the open
# custom parser and inference utilities.
sm_module(resnet_tensor_parser
          SOURCES ${CMAKE_SOURCE_DIR}/utils/nvdsinfer_customparser/nvdsinfer_custombboxparser.cpp
          INCLUDES ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer
          LIBS nvds_inferutils)
# The feeder's cudaMalloc/cudaMemcpy run on HIP through ms_cudart.
if(TARGET ms_cudart)
    sm_module(sample_video_feeder
              INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/module_shims
              LIBS ms_cudart)
endif()
# The ds3d feeder and renderer run on the open ds3d runtime.
if(TARGET gstelements_ds3d)
    sm_module(lidar_feeder INCLUDES ${CMAKE_SOURCE_DIR}/../includes/ds3d/common
              LIBS gstelements_ds3d)
    sm_module(ensemble_render INCLUDES ${CMAKE_SOURCE_DIR}/../includes/ds3d/common
              LIBS gstelements_ds3d)
endif()
