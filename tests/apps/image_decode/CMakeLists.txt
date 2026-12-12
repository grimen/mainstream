# Local suite. AMD acceptance is opt-in so the CPU serial gate does not
# launch a device workload.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME image_decode_cpu_contract
         COMMAND ${Python3_EXECUTABLE} -m unittest discover
                 -s ${CMAKE_CURRENT_SOURCE_DIR} -p test_contract.py)
set_tests_properties(image_decode_cpu_contract PROPERTIES TIMEOUT 60
                     WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)

option(IMAGE_DECODE_ENABLE_AMD "Register AMD device acceptance" OFF)
if(IMAGE_DECODE_ENABLE_AMD)
    add_test(NAME image_decode_amd_accept
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/harness.py
                     gpu-accept --build ${CMAKE_BINARY_DIR})
    set_tests_properties(image_decode_amd_accept PROPERTIES TIMEOUT 1800
                         ENVIRONMENT "IMAGE_DECODE_ALLOW_GPU=1"
                         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
    mainstream_archive_link_env(image_decode_amd_accept)
endif()
