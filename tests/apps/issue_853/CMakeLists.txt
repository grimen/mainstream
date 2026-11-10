find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_853_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)

option(ISSUE_853_ENABLE_AMD "Register retail analytics AMD acceptance" OFF)
if(ISSUE_853_ENABLE_AMD)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(ISSUE853_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
  pkg_check_modules(ISSUE853_MSGCONV REQUIRED IMPORTED_TARGET json-glib-1.0 uuid)
  get_filename_component(ISSUE853_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
  set(ISSUE853_ROOT "${ISSUE853_REPO}/examples/nvidia/deepstream_reference_apps/legacy_apps/deepstream-retail-analytics")

  add_executable(issue_853_retail "${ISSUE853_ROOT}/retail_iva.c")
  target_include_directories(issue_853_retail PRIVATE "${ISSUE853_REPO}/includes")
  target_link_libraries(issue_853_retail PRIVATE
    PkgConfig::ISSUE853_GST nvdsgst_meta nvds_meta nvds_yml_parser ms_cudart rt)
  set_target_properties(issue_853_retail PROPERTIES OUTPUT_NAME ds-retail-iva)

  add_library(issue_853_parser SHARED retail_parser.cpp)
  target_include_directories(issue_853_parser BEFORE PRIVATE
    "${ISSUE853_REPO}/src/libs/gstelements/nvinfer" "${ISSUE853_REPO}/includes")
  target_compile_features(issue_853_parser PRIVATE cxx_std_17)

  add_library(issue_853_msgconv SHARED
    "${ISSUE853_ROOT}/nvmsgconv/nvmsgconv.cpp"
    "${ISSUE853_ROOT}/nvmsgconv/deepstream_schema/deepstream_schema.cpp"
    "${ISSUE853_ROOT}/nvmsgconv/deepstream_schema/dsmeta_payload.cpp"
    "${ISSUE853_ROOT}/nvmsgconv/deepstream_schema/eventmsg_payload_peoplenet.cpp")
  target_include_directories(issue_853_msgconv PRIVATE
    "${ISSUE853_ROOT}" "${ISSUE853_ROOT}/nvmsgconv" "${ISSUE853_ROOT}/nvmsgconv/deepstream_schema"
    "${ISSUE853_REPO}/src/libs/nvmsgconv" "${ISSUE853_REPO}/includes")
  target_link_libraries(issue_853_msgconv PRIVATE PkgConfig::ISSUE853_MSGCONV yaml-cpp)
  set_target_properties(issue_853_msgconv PROPERTIES OUTPUT_NAME nvds_msgconv)

  add_test(NAME issue_853_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
      --app $<TARGET_FILE:issue_853_retail>
      --parser $<TARGET_FILE:issue_853_parser>
      --msgconv $<TARGET_FILE:issue_853_msgconv>
      --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins"
      --kafka-home /tmp/issue468-kafka/kafka_2.13-3.9.1)
  set_tests_properties(issue_853_amd_acceptance PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS hardware)
endif()
