find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME retail_basket_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)

option(RETAIL_BASKET_ENABLE_AMD "Register retail analytics AMD acceptance" OFF)
if(RETAIL_BASKET_ENABLE_AMD)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(RETAIL_BASKET_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
  pkg_check_modules(RETAIL_BASKET_MSGCONV REQUIRED IMPORTED_TARGET json-glib-1.0 uuid)
  get_filename_component(RETAIL_BASKET_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
  set(RETAIL_BASKET_ROOT "${RETAIL_BASKET_REPO}/examples/nvidia/deepstream_reference_apps/legacy_apps/deepstream-retail-analytics")

  add_executable(retail_basket_retail "${RETAIL_BASKET_ROOT}/retail_iva.c")
  target_include_directories(retail_basket_retail PRIVATE "${RETAIL_BASKET_REPO}/includes")
  target_link_libraries(retail_basket_retail PRIVATE
    PkgConfig::RETAIL_BASKET_GST nvdsgst_meta nvds_meta nvds_yml_parser ms_cudart rt)
  set_target_properties(retail_basket_retail PROPERTIES OUTPUT_NAME ds-retail-iva)

  add_library(retail_basket_parser SHARED retail_parser.cpp)
  target_include_directories(retail_basket_parser BEFORE PRIVATE
    "${RETAIL_BASKET_REPO}/src/libs/gstelements/nvinfer" "${RETAIL_BASKET_REPO}/includes")
  target_compile_features(retail_basket_parser PRIVATE cxx_std_17)

  add_library(retail_basket_msgconv SHARED
    "${RETAIL_BASKET_ROOT}/nvmsgconv/nvmsgconv.cpp"
    "${RETAIL_BASKET_ROOT}/nvmsgconv/deepstream_schema/deepstream_schema.cpp"
    "${RETAIL_BASKET_ROOT}/nvmsgconv/deepstream_schema/dsmeta_payload.cpp"
    "${RETAIL_BASKET_ROOT}/nvmsgconv/deepstream_schema/eventmsg_payload_peoplenet.cpp")
  target_include_directories(retail_basket_msgconv PRIVATE
    "${RETAIL_BASKET_ROOT}" "${RETAIL_BASKET_ROOT}/nvmsgconv" "${RETAIL_BASKET_ROOT}/nvmsgconv/deepstream_schema"
    "${RETAIL_BASKET_REPO}/src/libs/nvmsgconv" "${RETAIL_BASKET_REPO}/includes")
  target_link_libraries(retail_basket_msgconv PRIVATE PkgConfig::RETAIL_BASKET_MSGCONV yaml-cpp)
  set_target_properties(retail_basket_msgconv PROPERTIES OUTPUT_NAME nvds_msgconv)

  add_test(NAME retail_basket_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
      --app $<TARGET_FILE:retail_basket_retail>
      --parser $<TARGET_FILE:retail_basket_parser>
      --msgconv $<TARGET_FILE:retail_basket_msgconv>
      --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins"
      --kafka-home /tmp/tracker_3d_multi_view-kafka/kafka_2.13-3.9.1)
  set_tests_properties(retail_basket_amd_acceptance PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS hardware)
endif()
