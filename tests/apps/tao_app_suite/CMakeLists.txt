if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.18)
  project(tao_app_suite_cpu_contract NONE)
  enable_testing()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(TAO_APP_SUITE_REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
# c_nvocdr and py_nvocdr stay in the manifest as open_backend_absent and are not
# registered: nvocdr_apps_nvocdr runs both unmodified nvOCDR apps on the open
# libnvocdr_impl.so.
foreach(variant IN ITEMS
  c_detection c_classifier c_segmentation c_mdx c_pose
  c_preprocessing c_lpr py_detection py_instance_segmentation
  py_segmentation py_mdx py_pose py_lpr)
  add_test(NAME tao_app_suite_${variant}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_variant.py --variant ${variant})
  set_tests_properties(tao_app_suite_${variant} PROPERTIES
    SKIP_RETURN_CODE 77
    WORKING_DIRECTORY "${TAO_APP_SUITE_REPO}")
endforeach()
add_test(NAME tao_app_suite_contract
  COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR} -p test_contract.py)
set_tests_properties(tao_app_suite_contract PROPERTIES WORKING_DIRECTORY "${TAO_APP_SUITE_REPO}")

# Unmodified TAO apps, linked to mainstream instead of /opt/nvidia.
if(TARGET nvdsgst_meta AND TARGET nvds_yml_parser AND TARGET gstnvinfer)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(TAO_APP_SUITE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
  pkg_check_modules(TAO_APP_SUITE_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
  pkg_check_modules(TAO_APP_SUITE_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
  pkg_check_modules(TAO_APP_SUITE_X11 REQUIRED IMPORTED_TARGET x11)
  pkg_check_modules(TAO_APP_SUITE_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
  pkg_check_modules(TAO_APP_SUITE_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

  set(TAO_APP_SUITE_TAO "${TAO_APP_SUITE_REPO}/src/apps/tao_apps/apps")
  set(TAO_APP_SUITE_INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${TAO_APP_SUITE_REPO}/includes"
    "${TAO_APP_SUITE_REPO}/src/apps/common/includes"
    "${TAO_APP_SUITE_TAO}/tao_others/common")

  set(TAO_APP_SUITE_PREPROCESS_SO "${TAO_APP_SUITE_REPO}/tests/fixtures/tao_app_suite/libnvdspreprocess_tao474.so")
  add_custom_command(
    OUTPUT "${TAO_APP_SUITE_PREPROCESS_SO}"
    COMMAND /usr/bin/gcc -shared -fPIC -O2
            -o "${TAO_APP_SUITE_PREPROCESS_SO}"
            "${CMAKE_CURRENT_SOURCE_DIR}/preprocess_open.c"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/preprocess_open.c"
    VERBATIM)
  add_custom_target(tao_app_suite_preprocess_so DEPENDS "${TAO_APP_SUITE_PREPROCESS_SO}")

  function(tao_app_suite_app target output)
    add_executable(${target} ${ARGN} "${CMAKE_CURRENT_SOURCE_DIR}/amd_cuda_runtime_stub.cpp")
    set_source_files_properties(${ARGN} PROPERTIES COMPILE_FLAGS "-w")
    target_include_directories(${target} BEFORE PRIVATE ${TAO_APP_SUITE_INCLUDES})
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    target_compile_options(${target} PRIVATE -w)
    target_link_libraries(${target} PRIVATE
      PkgConfig::TAO_APP_SUITE_GST PkgConfig::TAO_APP_SUITE_YAML
      nvdsgst_meta nvds_meta nvds_yml_parser m ${CMAKE_DL_LIBS})
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}" LINKER_LANGUAGE CXX)
  endfunction()

  tao_app_suite_app(tao_app_suite_ds_tao_detection ds-tao-detection
    "${TAO_APP_SUITE_TAO}/tao_detection/deepstream_det_app.c")
  tao_app_suite_app(tao_app_suite_ds_tao_classifier ds-tao-classifier
    "${TAO_APP_SUITE_TAO}/tao_classifier/deepstream_clas_app.c")
  tao_app_suite_app(tao_app_suite_ds_tao_segmentation ds-tao-segmentation
    "${TAO_APP_SUITE_TAO}/tao_segmentation/deepstream_seg_app.c")
  set_source_files_properties(
    "${TAO_APP_SUITE_TAO}/tao_detection/deepstream_det_app.c"
    "${TAO_APP_SUITE_TAO}/tao_classifier/deepstream_clas_app.c"
    "${TAO_APP_SUITE_TAO}/tao_segmentation/deepstream_seg_app.c"
    PROPERTIES LANGUAGE CXX)


  tao_app_suite_app(tao_app_suite_lpr deepstream-lpr-app
    "${TAO_APP_SUITE_TAO}/tao_others/deepstream_lpr_app/deepstream_lpr_app.cpp"
    "${TAO_APP_SUITE_TAO}/tao_others/deepstream_lpr_app/deepstream_nvdsanalytics_meta.cpp"
    "${TAO_APP_SUITE_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(tao_app_suite_lpr PRIVATE PkgConfig::TAO_APP_SUITE_RTSP)

  tao_app_suite_app(tao_app_suite_pose deepstream-pose-classification-app
    "${TAO_APP_SUITE_TAO}/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.cpp"
    "${TAO_APP_SUITE_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(tao_app_suite_pose PRIVATE PkgConfig::TAO_APP_SUITE_RTSP PkgConfig::TAO_APP_SUITE_X11
                        PkgConfig::TAO_APP_SUITE_JSON)

  file(GLOB TAO_APP_SUITE_MDX_COMMON "${TAO_APP_SUITE_REPO}/src/apps/common/src/*.c")
  file(GLOB TAO_APP_SUITE_MDX_YAML "${TAO_APP_SUITE_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
  tao_app_suite_app(tao_app_suite_mdx deepstream-mdx-perception-app
    "${TAO_APP_SUITE_TAO}/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.c"
    "${TAO_APP_SUITE_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
    "${TAO_APP_SUITE_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
    "${TAO_APP_SUITE_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
    ${TAO_APP_SUITE_MDX_COMMON}
    ${TAO_APP_SUITE_MDX_YAML}
    "${TAO_APP_SUITE_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
    "${TAO_APP_SUITE_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c")
  target_include_directories(tao_app_suite_mdx BEFORE PRIVATE
    "${TAO_APP_SUITE_REPO}/src/apps/sample_apps/deepstream-app"
    "${TAO_APP_SUITE_REPO}/src/gst-utils/gstnvdscustomhelper")
  target_link_libraries(tao_app_suite_mdx PRIVATE
    PkgConfig::TAO_APP_SUITE_RTSP PkgConfig::TAO_APP_SUITE_X11 PkgConfig::TAO_APP_SUITE_JSON
    PkgConfig::TAO_APP_SUITE_CRYPTO nvds_logger nvds_msgbroker gst_helper gstelements_nvdssr)


  foreach(tao_app_suite_bin IN ITEMS
      tao_app_suite_ds_tao_detection tao_app_suite_ds_tao_classifier tao_app_suite_ds_tao_segmentation
      tao_app_suite_lpr tao_app_suite_pose tao_app_suite_mdx)
    add_dependencies(${tao_app_suite_bin} tao_app_suite_preprocess_so
      gstnvmultistream gstnvinfer gstnvdsosd gstnvmultistreamtiler
      gstnvvideoconvert gstnvurisrcbin gstnvv4l2dec gstnvv4l2enc gstnveglglessink
      gstnvtracker gstnvdslogger gstnvdspreprocess gstnvdspostprocess
      gstnvdsanalytics gstnvsegvisual)

  endforeach()
endif()


