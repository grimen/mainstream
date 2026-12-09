# CPU compile boundary for the unchanged two YOLO custom implementation sources.
find_package(PkgConfig REQUIRED)
pkg_check_modules(TRITON_YOLO_GLIB REQUIRED IMPORTED_TARGET glib-2.0)
get_filename_component(TRITON_YOLO_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TRITON_YOLO_APP_DIR "${TRITON_YOLO_REPO_ROOT}/src/apps/sample_apps/TritonOnnxYolo")
add_library(triton_yolo_nvinfer_parser_compile OBJECT
            "${TRITON_YOLO_APP_DIR}/nvdsinfer_custom_impl_yolo/nvdsinfer_custom_impl_yolo.cpp")
add_library(
    triton_yolo_triton_processor_compile OBJECT
    "${TRITON_YOLO_APP_DIR}/nvdsinferserver_custom_impl_yolo/nvdsinferserver_custom_process_yolo.cpp")
foreach(target triton_yolo_nvinfer_parser_compile triton_yolo_triton_processor_compile)
    target_compile_features(${target} PRIVATE cxx_std_14)
    target_include_directories(
        ${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${TRITON_YOLO_REPO_ROOT}/includes"
                          "${TRITON_YOLO_REPO_ROOT}/includes/nvdsinferserver")
    target_link_libraries(${target} PRIVATE PkgConfig::TRITON_YOLO_GLIB)
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME triton_yolo_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                         "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME triton_yolo_fixture COMMAND "${Python3_EXECUTABLE}"
                                        "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")
foreach(variant nvinferserver nvinfer compare)
    add_test(NAME triton_yolo_${variant}_acceptance
             COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
                     ${variant})
    set_tests_properties(triton_yolo_${variant}_acceptance PROPERTIES SKIP_REGULAR_EXPRESSION
                                                                    "^SKIP: #460" TIMEOUT 600)
endforeach()
set_tests_properties(triton_yolo_nvinferserver_acceptance PROPERTIES FIXTURES_SETUP
                                                                   triton_yolo_nvinferserver)
set_tests_properties(triton_yolo_nvinfer_acceptance PROPERTIES FIXTURES_SETUP triton_yolo_nvinfer)
set_tests_properties(triton_yolo_compare_acceptance
                     PROPERTIES FIXTURES_REQUIRED "triton_yolo_nvinferserver;triton_yolo_nvinfer")

if(TARGET deepstream-app
   AND TARGET nvds_meta
   AND TARGET gstnvinferserver
   AND TARGET gstnvinfer)
    pkg_check_modules(TRITON_YOLO_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    add_library(triton_yolo_parser SHARED
                "${TRITON_YOLO_APP_DIR}/nvdsinfer_custom_impl_yolo/nvdsinfer_custom_impl_yolo.cpp")
    add_library(
        triton_yolo_processor SHARED
        "${TRITON_YOLO_APP_DIR}/nvdsinferserver_custom_impl_yolo/nvdsinferserver_custom_process_yolo.cpp"
    )
    target_compile_features(triton_yolo_parser PRIVATE cxx_std_17)
    target_compile_features(triton_yolo_processor PRIVATE cxx_std_17)
    target_include_directories(
        triton_yolo_parser BEFORE PRIVATE "${TRITON_YOLO_REPO_ROOT}/src/libs/gstelements/nvinfer"
                                       "${TRITON_YOLO_REPO_ROOT}/includes")
    target_include_directories(
        triton_yolo_processor PRIVATE "${TRITON_YOLO_REPO_ROOT}/includes"
                                   "${TRITON_YOLO_REPO_ROOT}/includes/nvdsinferserver")
    target_link_libraries(triton_yolo_processor PRIVATE nvds_meta PkgConfig::TRITON_YOLO_GLIB
                                                     PkgConfig::TRITON_YOLO_GST)
    target_compile_options(triton_yolo_parser PRIVATE -w)
    target_compile_options(triton_yolo_processor PRIVATE -w)
    set_target_properties(triton_yolo_parser triton_yolo_processor PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                                        "${CMAKE_BINARY_DIR}/lib")
    add_dependencies(deepstream-app gstnvinferserver gstnvinfer triton_yolo_parser triton_yolo_processor)
    set_tests_properties(
        triton_yolo_nvinferserver_acceptance triton_yolo_nvinfer_acceptance triton_yolo_compare_acceptance
        PROPERTIES
            ENVIRONMENT
            "TRITON_YOLO_DEEPSTREAM_APP=$<TARGET_FILE:deepstream-app>;TRITON_YOLO_PARSER_SO=$<TARGET_FILE:triton_yolo_parser>;TRITON_YOLO_PROCESSOR_SO=$<TARGET_FILE:triton_yolo_processor>;TRITON_YOLO_MODEL=${TRITON_YOLO_REPO_ROOT}/tests/fixtures/triton_yolo/yolov3-10.onnx;TRITON_YOLO_MEDIA=${TRITON_YOLO_REPO_ROOT}/tests/fixtures/triton_yolo/person-car-8f.mp4;TRITON_YOLO_PLUGIN_DIR=${CMAKE_BINARY_DIR}/gst-plugins;TRITON_YOLO_EVIDENCE_DIR=${CMAKE_BINARY_DIR}/triton_yolo-evidence;MAINSTREAM_MXR_CACHE=${CMAKE_BINARY_DIR}/triton_yolo-mgx-cache"
    )
endif()
