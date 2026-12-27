# Unmodified Python Service Maker sample runtime checks.
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_EXECUTABLE)
    return()
endif()
get_filename_component(_psm_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
foreach(_variant flow1 flow2 flow3 flow4 flow5 pipeline1 pipeline2 pipeline3 pipeline4 pipeline5 flow_appsrc pipeline_appsrc pipeline_kafka flow_sr pipeline_sr pipeline_sr_cloud_signal flow_sr_kafka pipeline_sr_kafka)
    add_test(NAME pyservicemaker_sample_${_variant}
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/run_sample.py ${_variant})
    set_tests_properties(pyservicemaker_sample_${_variant} PROPERTIES TIMEOUT 90
        SKIP_REGULAR_EXPRESSION "^SKIP"
        ENVIRONMENT
        "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;PYTHONPATH=${_psm_repo}/src/bindings")
endforeach()
# A HIP build cannot allocate device surfaces on a host without an AMD GPU, so
# flow3 fails there. Run it with the GPU tests until the runtime handles that host.
set_tests_properties(pyservicemaker_sample_flow3 PROPERTIES LABELS hardware)
