# Unmodified upstream UCX sample, exercised over loopback in CPU CI (#441).
find_package(PkgConfig REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
pkg_check_modules(UCX_SAMPLE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(UCX_SAMPLE_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(UCX_SAMPLE_SRC
    ${UCX_SAMPLE_ROOT}/src/apps/sample_apps/deepstream-ucx-test/deepstream_ucx_test_app.c)
set(UCX_SAMPLE_CUDA_STUBS ${UCX_SAMPLE_ROOT}/tests/libs/gstelements/eglsink/stubs)
set_source_files_properties(${UCX_SAMPLE_SRC} PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_ucx_test_host ${UCX_SAMPLE_SRC}
               ${UCX_SAMPLE_CUDA_STUBS}/cuda_runtime_stub.c)
target_include_directories(deepstream_ucx_test_host PRIVATE ${UCX_SAMPLE_CUDA_STUBS}
                           ${UCX_SAMPLE_ROOT}/includes)
target_link_libraries(deepstream_ucx_test_host PRIVATE PkgConfig::UCX_SAMPLE_GST)
add_library(ucx_sample_contract_meta MODULE contract_meta.c)
target_include_directories(ucx_sample_contract_meta PRIVATE ${UCX_SAMPLE_ROOT}/includes)
target_link_libraries(ucx_sample_contract_meta PRIVATE gstelements_metautils nvdsgst_meta
                      nvds_meta PkgConfig::UCX_SAMPLE_GST)
set_target_properties(ucx_sample_contract_meta PROPERTIES PREFIX "")
add_dependencies(deepstream_ucx_test_host gstnvdsucx gstnvdsmetautils gstnvvideoconvert
                 gstnvmultistream gstnvdsosd gstnvv4l2enc gstnvv4l2dec gstnvinfer)

foreach(_mode 1 2 3)
    add_test(NAME deepstream_ucx_test_mode${_mode}
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/run_ucx_sample.py
                     ${_mode} $<TARGET_FILE:deepstream_ucx_test_host>
                     $<TARGET_FILE_DIR:gstnvdsucx>
                     $<TARGET_FILE:ucx_sample_contract_meta>)
    set_tests_properties(deepstream_ucx_test_mode${_mode} PROPERTIES
                         TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP:")
endforeach()
