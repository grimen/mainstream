# Contract checks for the seven unmodified C++ Service Maker samples.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
get_filename_component(_sm_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
foreach(_app IN ITEMS test1 test2 test3 test4 test5 appsrc sr)
    add_test(NAME service_maker_cpp_${_app}
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_sample.py
                     ${_app} --repo ${_sm_repo} --build ${CMAKE_BINARY_DIR})
    set_tests_properties(service_maker_cpp_${_app} PROPERTIES
        TIMEOUT 180 RUN_SERIAL TRUE)
endforeach()

add_test(NAME service_maker_cpp_test5_dynamic
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_sample.py
                 test5_dynamic --repo ${_sm_repo} --build ${CMAKE_BINARY_DIR})
set_tests_properties(service_maker_cpp_test5_dynamic PROPERTIES
    TIMEOUT 180 RUN_SERIAL TRUE)

add_test(NAME service_maker_cpp_appsrc_gpu
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_sample.py
                 appsrc_gpu --repo ${_sm_repo} --build ${CMAKE_BINARY_DIR})
set_tests_properties(service_maker_cpp_appsrc_gpu PROPERTIES
    TIMEOUT 180 RUN_SERIAL TRUE SKIP_REGULAR_EXPRESSION "^SKIP:")

add_executable(service_maker_source_config_contract source_config_contract.cpp)
target_link_libraries(service_maker_source_config_contract PRIVATE nvds_service_maker)
add_test(NAME service_maker_source_config_contract
         COMMAND service_maker_source_config_contract
                 ${_sm_repo}/src/service-maker/sources/apps/cpp/deepstream_test5_app/camera_list.yaml
                 ${_sm_repo}/src/service-maker/sources/apps/cpp/deepstream_test5_app/source_list_dynamic.yaml
                 ${_sm_repo}/src/service-maker/sources/apps/cpp/deepstream_test5_app/source_list_static.yaml)

add_executable(service_maker_event_meta_contract event_meta_contract.cpp)
target_link_libraries(service_maker_event_meta_contract PRIVATE nvds_service_maker)
add_test(NAME service_maker_event_meta_contract
         COMMAND service_maker_event_meta_contract)

# Public C++ API contracts (metadata.hpp, object.hpp, element.hpp, pipeline.hpp)
# on CPU-only GStreamer pipelines.
add_executable(service_maker_metadata_contract metadata_contract.cpp)
target_link_libraries(service_maker_metadata_contract PRIVATE nvds_service_maker)
add_test(NAME service_maker_metadata_contract COMMAND service_maker_metadata_contract)

add_executable(service_maker_object_contract object_contract.cpp)
target_link_libraries(service_maker_object_contract PRIVATE nvds_service_maker)
add_test(NAME service_maker_object_contract COMMAND service_maker_object_contract)

add_executable(service_maker_pipeline_contract pipeline_contract.cpp)
target_link_libraries(service_maker_pipeline_contract PRIVATE nvds_service_maker
                      nvdsgst_customhelper)
target_compile_definitions(service_maker_pipeline_contract PRIVATE
                           "NVDSLOGGER_PLUGIN=\"$<TARGET_FILE:gstnvdslogger>\"")
add_dependencies(service_maker_pipeline_contract gstnvdslogger)
add_test(NAME service_maker_pipeline_contract COMMAND service_maker_pipeline_contract)
set_tests_properties(service_maker_pipeline_contract PROPERTIES TIMEOUT 120)

# Signals, factories, wait/stop, smart record, runtime helpers, feeder/receiver
# handlers and metadata edges. Exports its NvBufSurface failure injection.
add_executable(service_maker_api_edges_contract api_edges_contract.cpp)
target_link_libraries(service_maker_api_edges_contract PRIVATE nvds_service_maker ${CMAKE_DL_LIBS})
set_target_properties(service_maker_api_edges_contract PROPERTIES ENABLE_EXPORTS ON)
add_test(NAME service_maker_api_edges_contract COMMAND service_maker_api_edges_contract)
set_tests_properties(service_maker_api_edges_contract PROPERTIES TIMEOUT 150)

# prepare/activate/run, signal handler wiring, attach refusals and objects
# made from type ids, checked against the header docs and reference apps.
add_executable(service_maker_lifecycle_contract lifecycle_contract.cpp)
target_link_libraries(service_maker_lifecycle_contract PRIVATE nvds_service_maker)
add_test(NAME service_maker_lifecycle_contract COMMAND service_maker_lifecycle_contract)
set_tests_properties(service_maker_lifecycle_contract PROPERTIES TIMEOUT 120)

# PerfMonitor, startRTSP, the model-engine watch, the tiler key/window handler
# and Object::type, checked against the Apache reference-app behaviour.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SM_RUNTIME_TEST_GST REQUIRED IMPORTED_TARGET gstreamer-video-1.0)
add_executable(service_maker_runtime_contract runtime_contract.cpp)
target_include_directories(service_maker_runtime_contract PRIVATE
                           ${_sm_repo}/src/apps/common/includes)
target_link_libraries(service_maker_runtime_contract PRIVATE nvds_service_maker
                      PkgConfig::SM_RUNTIME_TEST_GST ${CMAKE_DL_LIBS})
if(NVDS_SERVICE_MAKER_X11)
    target_compile_definitions(service_maker_runtime_contract PRIVATE SM_TEST_HAVE_X11)
    target_include_directories(service_maker_runtime_contract PRIVATE ${NVDS_SERVICE_MAKER_X11_INCLUDE_DIRS})
endif()
# The test interposes Xlib, so its definitions must be exported.
set_target_properties(service_maker_runtime_contract PROPERTIES ENABLE_EXPORTS ON)
add_test(NAME service_maker_runtime_contract COMMAND service_maker_runtime_contract)
set_tests_properties(service_maker_runtime_contract PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)

# The open plugin modules loaded through CommonFactory, Buffer / VideoBuffer,
# buffer probe handlers and DataFeeder / DataReceiver.
# Modules that exercise the loader: a plugin without a factory and unusual
# parameter specs, found through GST_PLUGIN_PATH.
set(_sm_test_modules ${CMAKE_CURRENT_BINARY_DIR}/test_modules)
foreach(_module IN ITEMS sm_test_plugin_only sm_test_params sm_test_badspec)
    add_library(${_module} SHARED test_modules/${_module}.cpp)
    target_link_libraries(${_module} PRIVATE nvds_service_maker)
    set_target_properties(${_module} PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${_sm_test_modules})
endforeach()
add_executable(service_maker_modules_contract modules_contract.cpp)
target_link_libraries(service_maker_modules_contract PRIVATE nvds_service_maker dl)
set_target_properties(service_maker_modules_contract PROPERTIES ENABLE_EXPORTS ON)
target_compile_definitions(service_maker_modules_contract PRIVATE
                           SM_TEST_MODULE_DIR="${_sm_test_modules}")
add_dependencies(service_maker_modules_contract sm_test_plugin_only sm_test_params
                 sm_test_badspec)
add_test(NAME service_maker_modules_contract COMMAND service_maker_modules_contract)
set_tests_properties(service_maker_modules_contract PROPERTIES TIMEOUT 120)

# Cloud2DeviceReceiver and smart_recording_action. The test replaces
# nv_msgbroker_subscribe, so its definitions must be exported.
add_executable(service_maker_c2d_contract c2d_contract.cpp)
target_link_libraries(service_maker_c2d_contract PRIVATE nvds_service_maker)
set_target_properties(service_maker_c2d_contract PROPERTIES ENABLE_EXPORTS ON)
add_test(NAME service_maker_c2d_contract COMMAND service_maker_c2d_contract)
set_tests_properties(service_maker_c2d_contract PROPERTIES TIMEOUT 60)

# Tensor and Buffer::extract / wrap, from tensor.hpp, buffer.hpp and the
# appsrc sample's extract(0).clone() / wrap round trip.
add_executable(service_maker_tensor_contract tensor_contract.cpp)
target_link_libraries(service_maker_tensor_contract PRIVATE nvds_service_maker)
add_test(NAME service_maker_tensor_contract COMMAND service_maker_tensor_contract)
set_tests_properties(service_maker_tensor_contract PROPERTIES TIMEOUT 60)

# lidar_feeder and ensemble_render with DS3D datamaps: the open lidar file
# loader feeds, a counting ds3d::datarender library renders.
if(TARGET gstelements_ds3d AND TARGET nvds_lidarfileread)
    add_library(sm_test_ds3d_render SHARED test_modules/sm_test_ds3d_render.cpp)
    target_include_directories(sm_test_ds3d_render PRIVATE ${_sm_repo}/includes)
    target_compile_features(sm_test_ds3d_render PRIVATE cxx_std_17)
    target_link_options(sm_test_ds3d_render PRIVATE -Wl,--no-undefined)
    add_executable(service_maker_ds3d_modules_contract ds3d_modules_contract.cpp)
    target_link_libraries(service_maker_ds3d_modules_contract PRIVATE nvds_service_maker dl)
    target_compile_definitions(service_maker_ds3d_modules_contract PRIVATE
        SM_TEST_DS3D_RENDER="$<TARGET_FILE:sm_test_ds3d_render>"
        SM_TEST_LIDAR_LOADER="$<TARGET_FILE:nvds_lidarfileread>")
    add_dependencies(service_maker_ds3d_modules_contract sm_test_ds3d_render nvds_lidarfileread
                     lidar_feeder ensemble_render)
    add_test(NAME service_maker_ds3d_modules_contract COMMAND service_maker_ds3d_modules_contract)
    set_tests_properties(service_maker_ds3d_modules_contract PROPERTIES TIMEOUT 60)
endif()

# measure_fps_probe's EOS reporting and smart_recording_action before it is
# attached, through the classes their module headers define.
add_executable(service_maker_module_units_contract module_units_contract.cpp)
target_include_directories(service_maker_module_units_contract PRIVATE
                           ${_sm_repo}/src/service-maker/sources/modules)
target_link_libraries(service_maker_module_units_contract PRIVATE nvds_service_maker)
add_test(NAME service_maker_module_units_contract COMMAND service_maker_module_units_contract)
set_tests_properties(service_maker_module_units_contract PROPERTIES TIMEOUT 60)
