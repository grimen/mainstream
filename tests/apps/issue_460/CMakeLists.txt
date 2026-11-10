# #460 CPU compile boundary for the unchanged two YOLO custom implementation sources.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE460_GLIB REQUIRED IMPORTED_TARGET glib-2.0)
get_filename_component(ISSUE460_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE460_APP_DIR "${ISSUE460_REPO_ROOT}/src/apps/sample_apps/TritonOnnxYolo")
add_library(issue_460_nvinfer_parser_compile OBJECT
            "${ISSUE460_APP_DIR}/nvdsinfer_custom_impl_yolo/nvdsinfer_custom_impl_yolo.cpp")
add_library(
    issue_460_triton_processor_compile OBJECT
    "${ISSUE460_APP_DIR}/nvdsinferserver_custom_impl_yolo/nvdsinferserver_custom_process_yolo.cpp")
foreach(target issue_460_nvinfer_parser_compile issue_460_triton_processor_compile)
    target_compile_features(${target} PRIVATE cxx_std_14)
    target_include_directories(
        ${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${ISSUE460_REPO_ROOT}/includes"
                          "${ISSUE460_REPO_ROOT}/includes/nvdsinferserver")
    target_link_libraries(${target} PRIVATE PkgConfig::ISSUE460_GLIB)
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_460_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                         "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME issue_460_fixture COMMAND "${Python3_EXECUTABLE}"
                                        "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")
foreach(variant nvinferserver nvinfer compare)
    add_test(NAME issue_460_${variant}_acceptance
             COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
                     ${variant})
    set_tests_properties(issue_460_${variant}_acceptance PROPERTIES SKIP_REGULAR_EXPRESSION
                                                                    "^SKIP: #460" TIMEOUT 600)
endforeach()
set_tests_properties(issue_460_nvinferserver_acceptance PROPERTIES FIXTURES_SETUP
                                                                   issue_460_nvinferserver)
set_tests_properties(issue_460_nvinfer_acceptance PROPERTIES FIXTURES_SETUP issue_460_nvinfer)
set_tests_properties(issue_460_compare_acceptance
                     PROPERTIES FIXTURES_REQUIRED "issue_460_nvinferserver;issue_460_nvinfer")

if(TARGET deepstream-app
   AND TARGET nvds_meta
   AND TARGET gstnvinferserver
   AND TARGET gstnvinfer)
    pkg_check_modules(ISSUE460_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    add_library(issue460_parser SHARED
                "${ISSUE460_APP_DIR}/nvdsinfer_custom_impl_yolo/nvdsinfer_custom_impl_yolo.cpp")
    add_library(
        issue460_processor SHARED
        "${ISSUE460_APP_DIR}/nvdsinferserver_custom_impl_yolo/nvdsinferserver_custom_process_yolo.cpp"
    )
    target_compile_features(issue460_parser PRIVATE cxx_std_17)
    target_compile_features(issue460_processor PRIVATE cxx_std_17)
    target_include_directories(
        issue460_parser BEFORE PRIVATE "${ISSUE460_REPO_ROOT}/src/libs/gstelements/nvinfer"
                                       "${ISSUE460_REPO_ROOT}/includes")
    target_include_directories(
        issue460_processor PRIVATE "${ISSUE460_REPO_ROOT}/includes"
                                   "${ISSUE460_REPO_ROOT}/includes/nvdsinferserver")
    target_link_libraries(issue460_processor PRIVATE nvds_meta PkgConfig::ISSUE460_GLIB
                                                     PkgConfig::ISSUE460_GST)
    target_compile_options(issue460_parser PRIVATE -w)
    target_compile_options(issue460_processor PRIVATE -w)
    set_target_properties(issue460_parser issue460_processor PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                                        "${CMAKE_BINARY_DIR}/lib")
    add_dependencies(deepstream-app gstnvinferserver gstnvinfer issue460_parser issue460_processor)
    set_tests_properties(
        issue_460_nvinferserver_acceptance issue_460_nvinfer_acceptance issue_460_compare_acceptance
        PROPERTIES
            ENVIRONMENT
            "ISSUE460_DEEPSTREAM_APP=$<TARGET_FILE:deepstream-app>;ISSUE460_PARSER_SO=$<TARGET_FILE:issue460_parser>;ISSUE460_PROCESSOR_SO=$<TARGET_FILE:issue460_processor>;ISSUE460_MODEL=${ISSUE460_REPO_ROOT}/tests/fixtures/issue_460/yolov3-10.onnx;ISSUE460_MEDIA=${ISSUE460_REPO_ROOT}/tests/fixtures/issue_460/person-car-8f.mp4;ISSUE460_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;ISSUE460_EVIDENCE_DIR=${CMAKE_BINARY_DIR}/issue460-evidence;MAINSTREAM_MXR_CACHE=${CMAKE_BINARY_DIR}/issue460-mgx-cache"
    )
endif()
