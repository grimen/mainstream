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
add_test(NAME service_maker_pipeline_contract COMMAND service_maker_pipeline_contract)
set_tests_properties(service_maker_pipeline_contract PROPERTIES TIMEOUT 120)

# Signals, factories, wait/stop, smart record, runtime helpers, feeder/receiver
# handlers and metadata edges. Exports its NvBufSurface failure injection.
add_executable(service_maker_api_edges_contract api_edges_contract.cpp)
target_link_libraries(service_maker_api_edges_contract PRIVATE nvds_service_maker ${CMAKE_DL_LIBS})
set_target_properties(service_maker_api_edges_contract PROPERTIES ENABLE_EXPORTS ON)
add_test(NAME service_maker_api_edges_contract COMMAND service_maker_api_edges_contract)
set_tests_properties(service_maker_api_edges_contract PROPERTIES TIMEOUT 150)
