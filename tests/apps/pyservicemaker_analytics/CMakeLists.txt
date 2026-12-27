# Run the unmodified Flow and Pipeline analytics samples on generated clips.
# Flow runs on CPU. Pipeline sets nvstreammux compute-hw=1, so it needs HIP:
# it skips (77) without /dev/kfd, and fails then under MAINSTREAM_REQUIRE_AMD=1.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
get_filename_component(_analytics_repo "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(_analytics_app ${_analytics_repo}/examples/nvidia/deepstream_reference_apps/pyservicemaker_sample_apps)
set(_analytics_config ${_analytics_repo}/src/apps/sample_apps/deepstream-nvdsanalytics-test)
foreach(_api flow pipeline)
    add_test(NAME pyservicemaker_analytics_${_api}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_analytics_samples.py
            --api ${_api}
            --app-root ${_analytics_app}
            --config-dir ${_analytics_config}
            --parser $<TARGET_FILE:pyds_analytics_parser>
            --plugin-dir $<TARGET_FILE_DIR:gstnvvideoconvert>
            --bindings ${_analytics_repo}/src/bindings)
    set_tests_properties(pyservicemaker_analytics_${_api} PROPERTIES
        TIMEOUT 240 SKIP_REGULAR_EXPRESSION "(^|\\n)SKIP: " SKIP_RETURN_CODE 77)
endforeach()
# A HIP build cannot allocate device surfaces on a host without an AMD GPU, so
# the Flow sample fails there. Run it with the GPU tests until the runtime handles that host.
set_tests_properties(pyservicemaker_analytics_flow PROPERTIES LABELS hardware)
