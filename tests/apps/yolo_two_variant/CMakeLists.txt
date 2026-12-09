find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(YOLO_TWO_VARIANT_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME yolo_two_variant_cpu_contract
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}" -p test_collect.py -v)
add_test(NAME yolo_two_variant_kitti_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
set_tests_properties(yolo_two_variant_kitti_acceptance PROPERTIES
    SKIP_REGULAR_EXPRESSION "^SKIP: #656" TIMEOUT 600)

if(TARGET deepstream-app AND TARGET triton_yolo_parser AND TARGET triton_yolo_processor)
    set_tests_properties(yolo_two_variant_kitti_acceptance PROPERTIES ENVIRONMENT
        "YOLO_TWO_VARIANT_DEEPSTREAM_APP=$<TARGET_FILE:deepstream-app>;YOLO_TWO_VARIANT_PARSER_SO=$<TARGET_FILE:triton_yolo_parser>;YOLO_TWO_VARIANT_PROCESSOR_SO=$<TARGET_FILE:triton_yolo_processor>;YOLO_TWO_VARIANT_MODEL=${YOLO_TWO_VARIANT_REPO_ROOT}/tests/fixtures/triton_yolo/yolov3-10.onnx;YOLO_TWO_VARIANT_MEDIA=${YOLO_TWO_VARIANT_REPO_ROOT}/tests/fixtures/triton_yolo/person-car-8f.mp4;YOLO_TWO_VARIANT_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;YOLO_TWO_VARIANT_EVIDENCE_DIR=${CMAKE_BINARY_DIR}/yolo_two_variant-evidence;MAINSTREAM_MXR_CACHE=${CMAKE_BINARY_DIR}/yolo_two_variant-mgx-cache")
endif()
