# Build the sample with its upstream Makefile, outside the source tree.
find_program(DYNAMICSRCBIN_MAKE make REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(_sample_dir
    ${CMAKE_SOURCE_DIR}/../examples/nvidia/deepstream_reference_apps/deepstream-dynamicsrcbin-test)
set(_build_dir ${CMAKE_CURRENT_BINARY_DIR}/upstream)
set(_app ${_build_dir}/deepstream-dynamicsrcbin-test)
add_custom_command(
    OUTPUT ${_app}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${_build_dir}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_sample_dir}/Makefile
            ${_sample_dir}/deepstream_dynamicsrcbin_test.c ${_build_dir}
    COMMAND ${DYNAMICSRCBIN_MAKE} -C ${_build_dir} CUDA_VER=0
    DEPENDS ${_sample_dir}/Makefile ${_sample_dir}/deepstream_dynamicsrcbin_test.c
    VERBATIM)
add_custom_target(deepstream_dynamicsrcbin_sample ALL DEPENDS ${_app})
add_dependencies(deepstream_dynamicsrcbin_sample gstnvdynamicsrcbin gstnvurisrcbin gstnvv4l2dec)
add_test(NAME deepstream_dynamicsrcbin_app
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_sample.py ${_app})
set_tests_properties(
    deepstream_dynamicsrcbin_app PROPERTIES TIMEOUT 45 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                            "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
