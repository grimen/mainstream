find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(YOLO_DEEPSTREAM_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(YOLO_DEEPSTREAM_SOURCE "${YOLO_DEEPSTREAM_REPO}/examples/nvidia/yolo_deepstream/deepstream_yolo")

add_test(NAME yolo_deepstream_source
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_source_contract.py" --repo
                 "${YOLO_DEEPSTREAM_REPO}")
add_test(NAME yolo_deepstream_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_oracle.py)
set_tests_properties(yolo_deepstream_source yolo_deepstream_oracle PROPERTIES TIMEOUT 30)

option(YOLO_DEEPSTREAM_ENABLE_AMD "Register yolo_deepstream AMD acceptance" OFF)
if(YOLO_DEEPSTREAM_ENABLE_AMD)
    if(NOT TARGET deepstream-app)
        message(FATAL_ERROR "YOLO_DEEPSTREAM_ENABLE_AMD requires the mainstream src build")
    endif()
    add_library(yolo_deepstream_yolo_parser SHARED
                "${YOLO_DEEPSTREAM_SOURCE}/nvdsinfer_custom_impl_Yolo/nvdsparsebbox_Yolo.cpp")
    target_include_directories(
        yolo_deepstream_yolo_parser PRIVATE "${YOLO_DEEPSTREAM_REPO}/src/libs/gstelements/nvinfer"
                                      "${YOLO_DEEPSTREAM_REPO}/includes")
    target_compile_features(yolo_deepstream_yolo_parser PRIVATE cxx_std_11)
    set_target_properties(yolo_deepstream_yolo_parser PROPERTIES OUTPUT_NAME nvdsinfer_custom_impl_Yolo)

    add_test(
        NAME yolo_deepstream_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --app
            $<TARGET_FILE:deepstream-app> --parser $<TARGET_FILE:yolo_deepstream_yolo_parser>
            --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(yolo_deepstream_amd_acceptance PROPERTIES TIMEOUT 360 RUN_SERIAL TRUE LABELS
                                                             hardware)
endif()
