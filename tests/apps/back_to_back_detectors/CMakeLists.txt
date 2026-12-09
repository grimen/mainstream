find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME back_to_back_detectors_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)

option(BACK_TO_BACK_DETECTORS_ENABLE_AMD "Register back-to-back detector AMD acceptance" OFF)
if(BACK_TO_BACK_DETECTORS_ENABLE_AMD)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(BACK_TO_BACK_DETECTORS_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
  get_filename_component(BACK_TO_BACK_DETECTORS_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
  set(BACK_TO_BACK_DETECTORS_APP "${BACK_TO_BACK_DETECTORS_REPO}/examples/nvidia/deepstream_reference_apps/legacy_apps/back-to-back-detectors")
  add_executable(back_to_back_detectors_back_to_back "${BACK_TO_BACK_DETECTORS_APP}/back_to_back_detectors.c")
  target_include_directories(back_to_back_detectors_back_to_back PRIVATE "${BACK_TO_BACK_DETECTORS_REPO}/includes")
  target_link_libraries(back_to_back_detectors_back_to_back PRIVATE PkgConfig::BACK_TO_BACK_DETECTORS_GST nvdsgst_meta nvds_meta ms_cudart)
  set_target_properties(back_to_back_detectors_back_to_back PROPERTIES OUTPUT_NAME back-to-back-detectors)

  add_library(back_to_back_detectors_yolo_parser SHARED "${BACK_TO_BACK_DETECTORS_REPO}/tests/apps/parallel_inference/yolo_parser.cpp")
  target_include_directories(back_to_back_detectors_yolo_parser BEFORE PRIVATE
    "${BACK_TO_BACK_DETECTORS_REPO}/src/libs/gstelements/nvinfer" "${BACK_TO_BACK_DETECTORS_REPO}/includes")
  target_compile_features(back_to_back_detectors_yolo_parser PRIVATE cxx_std_17)
  set_target_properties(back_to_back_detectors_yolo_parser PROPERTIES OUTPUT_NAME nvdsinfer_custom_impl_Yolo)

  add_test(NAME back_to_back_detectors_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
      --app $<TARGET_FILE:back_to_back_detectors_back_to_back>
      --parser $<TARGET_FILE:back_to_back_detectors_yolo_parser>
      --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins")
  set_tests_properties(back_to_back_detectors_amd_acceptance PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS hardware)
endif()
