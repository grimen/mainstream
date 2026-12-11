# The CPU contract always runs. The AMD ctest is off unless INFER_TENSOR_META_ENABLE_AMD is set,
# so CPU CI cannot skip-succeed.
find_package(PkgConfig REQUIRED)
pkg_check_modules(INFER_TENSOR_META_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(INFER_TENSOR_META_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(INFER_TENSOR_META_APP "${INFER_TENSOR_META_ROOT}/src/apps/sample_apps/deepstream-infer-tensor-meta-test")
set(INFER_TENSOR_META_PARSER
    "${INFER_TENSOR_META_ROOT}/src/utils/nvdsinfer_customparser/nvdsinfer_custombboxparser.cpp")
set_source_files_properties("${INFER_TENSOR_META_APP}/deepstream_infer_tensor_meta_test.cpp"
                            "${INFER_TENSOR_META_PARSER}" PROPERTIES COMPILE_OPTIONS "-w")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME infer_tensor_meta_contract_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                                "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_*.py")
set_tests_properties(infer_tensor_meta_contract_oracle PROPERTIES LABELS "ci-native-samples" TIMEOUT 60)

option(INFER_TENSOR_META_ENABLE_AMD "Register AMD device acceptance" OFF)
if(INFER_TENSOR_META_ENABLE_AMD)
    add_executable(infer_tensor_meta_sample "${INFER_TENSOR_META_APP}/deepstream_infer_tensor_meta_test.cpp"
                                    "${INFER_TENSOR_META_PARSER}" observe.cpp version.cpp)
    target_include_directories(
        infer_tensor_meta_sample BEFORE PRIVATE "${INFER_TENSOR_META_ROOT}/src/libs/gstelements/nvinfer"
                                        "${INFER_TENSOR_META_ROOT}/includes")
    target_link_libraries(
        infer_tensor_meta_sample
        PRIVATE PkgConfig::INFER_TENSOR_META_GST
                nvdsgst_meta
                nvds_meta
                nvds_inferutils
                ms_cudart
                m
                ${CMAKE_DL_LIBS})
    target_link_options(infer_tensor_meta_sample PRIVATE -Wl,--wrap=gst_pad_add_probe)
    target_compile_features(infer_tensor_meta_sample PRIVATE cxx_std_17)
    set_target_properties(infer_tensor_meta_sample PROPERTIES OUTPUT_NAME deepstream-infer-tensor-meta-app)
    add_dependencies(
        infer_tensor_meta_sample
        gstnvinfer
        gstnvvideoconvert
        gstnvmultistream
        gstnvmultistreamtiler
        gstnvdsosd
        gstnvv4l2dec
        gstnveglglessink)
    add_test(
        NAME infer_tensor_meta_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:infer_tensor_meta_sample>" "${INFER_TENSOR_META_ROOT}" "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(
        infer_tensor_meta_acceptance
        PROPERTIES TIMEOUT
                   600
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
else()
    mainstream_opt_in_tests(INFER_TENSOR_META_ENABLE_AMD infer_tensor_meta_acceptance)
    add_executable(
        infer_tensor_meta_sample "${INFER_TENSOR_META_APP}/deepstream_infer_tensor_meta_test.cpp"
                         "${INFER_TENSOR_META_PARSER}" observe.cpp version.cpp cuda_compile_stub.cpp)
    target_include_directories(infer_tensor_meta_sample BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
                                                               "${INFER_TENSOR_META_ROOT}/includes")
    target_link_libraries(infer_tensor_meta_sample PRIVATE PkgConfig::INFER_TENSOR_META_GST nvdsgst_meta nvds_meta
                                                   nvds_inferutils m ${CMAKE_DL_LIBS})
    target_link_options(infer_tensor_meta_sample PRIVATE -Wl,--wrap=gst_pad_add_probe)
    target_compile_features(infer_tensor_meta_sample PRIVATE cxx_std_17)
    set_target_properties(infer_tensor_meta_sample PROPERTIES OUTPUT_NAME
                                                      deepstream-infer-tensor-meta-app-cpu-stub)
endif()
