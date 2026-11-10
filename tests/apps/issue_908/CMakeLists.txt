find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE908_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE908_SOURCE "${ISSUE908_REPO}/examples/nvidia/yolo_deepstream/deepstream_yolo")

add_test(NAME issue_908_source
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_source_contract.py" --repo
                 "${ISSUE908_REPO}")
add_test(NAME issue_908_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_oracle.py)
set_tests_properties(issue_908_source issue_908_oracle PROPERTIES TIMEOUT 30)

option(ISSUE_908_ENABLE_AMD "Register yolo_deepstream AMD acceptance" OFF)
if(ISSUE_908_ENABLE_AMD)
    if(NOT TARGET deepstream-app)
        message(FATAL_ERROR "ISSUE_908_ENABLE_AMD requires the mainstream src build")
    endif()
    add_library(issue_908_yolo_parser SHARED
                "${ISSUE908_SOURCE}/nvdsinfer_custom_impl_Yolo/nvdsparsebbox_Yolo.cpp")
    target_include_directories(
        issue_908_yolo_parser PRIVATE "${ISSUE908_REPO}/src/libs/gstelements/nvinfer"
                                      "${ISSUE908_REPO}/includes")
    target_compile_features(issue_908_yolo_parser PRIVATE cxx_std_11)
    set_target_properties(issue_908_yolo_parser PROPERTIES OUTPUT_NAME nvdsinfer_custom_impl_Yolo)

    add_test(
        NAME issue_908_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --app
            $<TARGET_FILE:deepstream-app> --parser $<TARGET_FILE:issue_908_yolo_parser>
            --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(issue_908_amd_acceptance PROPERTIES TIMEOUT 360 RUN_SERIAL TRUE LABELS
                                                             hardware)
endif()
