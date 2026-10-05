find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE656_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME issue_656_cpu_contract
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}" -p test_collect.py -v)
add_test(NAME issue_656_kitti_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
set_tests_properties(issue_656_kitti_acceptance PROPERTIES
    SKIP_REGULAR_EXPRESSION "^SKIP: #656" TIMEOUT 600)

if(TARGET deepstream-app AND TARGET issue460_parser AND TARGET issue460_processor)
    set_tests_properties(issue_656_kitti_acceptance PROPERTIES ENVIRONMENT
        "ISSUE656_DEEPSTREAM_APP=$<TARGET_FILE:deepstream-app>;ISSUE656_PARSER_SO=$<TARGET_FILE:issue460_parser>;ISSUE656_PROCESSOR_SO=$<TARGET_FILE:issue460_processor>;ISSUE656_MODEL=${ISSUE656_REPO_ROOT}/tests/fixtures/issue_460/yolov3-10.onnx;ISSUE656_MEDIA=${ISSUE656_REPO_ROOT}/tests/fixtures/issue_460/person-car-8f.mp4;ISSUE656_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;ISSUE656_EVIDENCE_DIR=${CMAKE_BINARY_DIR}/issue656-evidence;MAINSTREAM_MXR_CACHE=${CMAKE_BINARY_DIR}/issue656-mgx-cache")
endif()
