find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_851_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)

option(ISSUE_851_ENABLE_AMD "Register back-to-back detector AMD acceptance" OFF)
if(ISSUE_851_ENABLE_AMD)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(ISSUE851_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
  get_filename_component(ISSUE851_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
  set(ISSUE851_APP "${ISSUE851_REPO}/examples/nvidia/deepstream_reference_apps/legacy_apps/back-to-back-detectors")
  add_executable(issue_851_back_to_back "${ISSUE851_APP}/back_to_back_detectors.c")
  target_include_directories(issue_851_back_to_back PRIVATE "${ISSUE851_REPO}/includes")
  target_link_libraries(issue_851_back_to_back PRIVATE PkgConfig::ISSUE851_GST nvdsgst_meta nvds_meta ms_cudart)
  set_target_properties(issue_851_back_to_back PROPERTIES OUTPUT_NAME back-to-back-detectors)

  add_library(issue_851_yolo_parser SHARED "${ISSUE851_REPO}/tests/apps/issue_462/yolo_parser.cpp")
  target_include_directories(issue_851_yolo_parser BEFORE PRIVATE
    "${ISSUE851_REPO}/src/libs/gstelements/nvinfer" "${ISSUE851_REPO}/includes")
  target_compile_features(issue_851_yolo_parser PRIVATE cxx_std_17)
  set_target_properties(issue_851_yolo_parser PROPERTIES OUTPUT_NAME nvdsinfer_custom_impl_Yolo)

  add_test(NAME issue_851_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
      --app $<TARGET_FILE:issue_851_back_to_back>
      --parser $<TARGET_FILE:issue_851_yolo_parser>
      --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins")
  set_tests_properties(issue_851_amd_acceptance PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS hardware)
endif()
