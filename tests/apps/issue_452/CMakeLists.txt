# Packet 452. The CPU contract always runs. The AMD ctest is off unless ISSUE_452_ENABLE_AMD is set,
# so CPU CI cannot skip-succeed.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE452_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(ISSUE452_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE452_APP "${ISSUE452_ROOT}/src/apps/sample_apps/deepstream-infer-tensor-meta-test")
set(ISSUE452_PARSER
    "${ISSUE452_ROOT}/src/utils/nvdsinfer_customparser/nvdsinfer_custombboxparser.cpp")
set_source_files_properties("${ISSUE452_APP}/deepstream_infer_tensor_meta_test.cpp"
                            "${ISSUE452_PARSER}" PROPERTIES COMPILE_OPTIONS "-w")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_452_contract_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                                "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_*.py")
set_tests_properties(issue_452_contract_oracle PROPERTIES LABELS "ci-native-samples" TIMEOUT 60)

option(ISSUE_452_ENABLE_AMD "Register Issue 452 AMD device acceptance" OFF)
if(ISSUE_452_ENABLE_AMD)
    add_executable(issue_452_sample "${ISSUE452_APP}/deepstream_infer_tensor_meta_test.cpp"
                                    "${ISSUE452_PARSER}" observe.cpp version.cpp)
    target_include_directories(
        issue_452_sample BEFORE PRIVATE "${ISSUE452_ROOT}/src/libs/gstelements/nvinfer"
                                        "${ISSUE452_ROOT}/includes")
    target_link_libraries(
        issue_452_sample
        PRIVATE PkgConfig::ISSUE452_GST
                nvdsgst_meta
                nvds_meta
                nvds_inferutils
                ms_cudart
                m
                ${CMAKE_DL_LIBS})
    target_link_options(issue_452_sample PRIVATE -Wl,--wrap=gst_pad_add_probe)
    target_compile_features(issue_452_sample PRIVATE cxx_std_17)
    set_target_properties(issue_452_sample PROPERTIES OUTPUT_NAME deepstream-infer-tensor-meta-app)
    add_dependencies(
        issue_452_sample
        gstnvinfer
        gstnvvideoconvert
        gstnvmultistream
        gstnvmultistreamtiler
        gstnvdsosd
        gstnvv4l2dec
        gstnveglglessink)
    add_test(
        NAME issue_452_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:issue_452_sample>" "${ISSUE452_ROOT}" "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(
        issue_452_acceptance
        PROPERTIES TIMEOUT
                   600
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
else()
    add_executable(
        issue_452_sample "${ISSUE452_APP}/deepstream_infer_tensor_meta_test.cpp"
                         "${ISSUE452_PARSER}" observe.cpp version.cpp cuda_compile_stub.cpp)
    target_include_directories(issue_452_sample BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
                                                               "${ISSUE452_ROOT}/includes")
    target_link_libraries(issue_452_sample PRIVATE PkgConfig::ISSUE452_GST nvdsgst_meta nvds_meta
                                                   nvds_inferutils m ${CMAKE_DL_LIBS})
    target_link_options(issue_452_sample PRIVATE -Wl,--wrap=gst_pad_add_probe)
    target_compile_features(issue_452_sample PRIVATE cxx_std_17)
    set_target_properties(issue_452_sample PROPERTIES OUTPUT_NAME
                                                      deepstream-infer-tensor-meta-app-cpu-stub)
endif()
