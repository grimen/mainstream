# The CPU contract never opens the GPU. The AMD test skips only when /dev/kfd or
# renderD128 is absent. A present card that fails is a failure.
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)

add_test(NAME flow_anomaly_cpu_contract COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                             ${CMAKE_CURRENT_SOURCE_DIR} -p test_contract.py)
set_tests_properties(flow_anomaly_cpu_contract PROPERTIES TIMEOUT 120 WORKING_DIRECTORY
                                                       ${CMAKE_SOURCE_DIR}/..)

add_test(NAME flow_anomaly_amd_accept
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/harness.py gpu-accept --build
                 ${CMAKE_BINARY_DIR})
set_tests_properties(
    flow_anomaly_amd_accept
    PROPERTIES TIMEOUT
               1800
               RUN_SERIAL
               TRUE
               SKIP_RETURN_CODE
               77
               WORKING_DIRECTORY
               ${CMAKE_SOURCE_DIR}/..
               LABELS
               "hardware")

add_test(
    NAME anomaly_reference_anomaly_accept
    COMMAND
        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/harness.py gpu-accept --build
        ${CMAKE_BINARY_DIR} --reference-apps
        ${CMAKE_SOURCE_DIR}/../examples/nvidia/deepstream_reference_apps)
set_tests_properties(
    anomaly_reference_anomaly_accept
    PROPERTIES TIMEOUT
               1800
               RUN_SERIAL
               TRUE
               SKIP_RETURN_CODE
               77
               WORKING_DIRECTORY
               ${CMAKE_SOURCE_DIR}/..
               LABELS
               "hardware")
mainstream_archive_link_env(flow_anomaly_amd_accept anomaly_reference_anomaly_accept)
