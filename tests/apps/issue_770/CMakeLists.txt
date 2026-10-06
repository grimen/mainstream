# Unmodified tao_apps, linked to ms_cudart. No per-test CUDA or TensorRT stub.
if(TARGET nvdsgst_meta AND TARGET nvds_yml_parser AND TARGET gstnvinfer AND TARGET ms_cudart)
  find_package(PkgConfig REQUIRED)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  pkg_check_modules(ISSUE770_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
  pkg_check_modules(ISSUE770_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
  pkg_check_modules(ISSUE770_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
  pkg_check_modules(ISSUE770_X11 REQUIRED IMPORTED_TARGET x11)
  pkg_check_modules(ISSUE770_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
  pkg_check_modules(ISSUE770_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

  set(ISSUE770_REPO "${CMAKE_SOURCE_DIR}/..")
  set(ISSUE770_TAO "${ISSUE770_REPO}/src/apps/tao_apps/apps")
  set(ISSUE770_INCLUDES
    "${ISSUE770_REPO}/includes"
    "${ISSUE770_REPO}/src/apps/common/includes"
    "${ISSUE770_TAO}/tao_others/common")

  function(issue770_app target output)
    add_executable(${target} ${ARGN})
    set_source_files_properties(${ARGN} PROPERTIES COMPILE_FLAGS "-w")
    target_include_directories(${target} BEFORE PRIVATE ${ISSUE770_INCLUDES})
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    target_compile_options(${target} PRIVATE -w)
    target_link_libraries(${target} PRIVATE
      ms_cudart PkgConfig::ISSUE770_GST PkgConfig::ISSUE770_YAML
      nvdsgst_meta nvds_meta nvds_yml_parser m ${CMAKE_DL_LIBS})
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}" LINKER_LANGUAGE CXX)
  endfunction()

  issue770_app(issue770_ds_tao_detection ds-tao-detection
    "${ISSUE770_TAO}/tao_detection/deepstream_det_app.c")
  issue770_app(issue770_ds_tao_classifier ds-tao-classifier
    "${ISSUE770_TAO}/tao_classifier/deepstream_clas_app.c")
  issue770_app(issue770_ds_tao_segmentation ds-tao-segmentation
    "${ISSUE770_TAO}/tao_segmentation/deepstream_seg_app.c")
  set_source_files_properties(
    "${ISSUE770_TAO}/tao_detection/deepstream_det_app.c"
    "${ISSUE770_TAO}/tao_classifier/deepstream_clas_app.c"
    "${ISSUE770_TAO}/tao_segmentation/deepstream_seg_app.c"
    PROPERTIES LANGUAGE CXX)

  issue770_app(issue770_lpr deepstream-lpr-app
    "${ISSUE770_TAO}/tao_others/deepstream_lpr_app/deepstream_lpr_app.cpp"
    "${ISSUE770_TAO}/tao_others/deepstream_lpr_app/deepstream_nvdsanalytics_meta.cpp"
    "${ISSUE770_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(issue770_lpr PRIVATE PkgConfig::ISSUE770_RTSP)

  issue770_app(issue770_pose deepstream-pose-classification-app
    "${ISSUE770_TAO}/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.cpp"
    "${ISSUE770_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(issue770_pose PRIVATE PkgConfig::ISSUE770_RTSP PkgConfig::ISSUE770_X11
                        PkgConfig::ISSUE770_JSON)

  file(GLOB ISSUE770_MDX_COMMON "${ISSUE770_REPO}/src/apps/common/src/*.c")
  file(GLOB ISSUE770_MDX_YAML "${ISSUE770_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
  issue770_app(issue770_mdx deepstream-mdx-perception-app
    "${ISSUE770_TAO}/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.c"
    "${ISSUE770_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
    "${ISSUE770_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
    "${ISSUE770_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
    ${ISSUE770_MDX_COMMON}
    ${ISSUE770_MDX_YAML}
    "${ISSUE770_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
    "${ISSUE770_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c")
  target_include_directories(issue770_mdx BEFORE PRIVATE
    "${ISSUE770_REPO}/src/apps/sample_apps/deepstream-app"
    "${ISSUE770_REPO}/src/gst-utils/gstnvdscustomhelper")
  target_link_libraries(issue770_mdx PRIVATE
    PkgConfig::ISSUE770_RTSP PkgConfig::ISSUE770_X11 PkgConfig::ISSUE770_JSON
    PkgConfig::ISSUE770_CRYPTO nvds_logger nvds_msgbroker gst_helper gstelements_nvdssr)

  add_test(NAME issue_770_tao_apps
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_tao_apps.py
            --repo ${CMAKE_SOURCE_DIR}/..
            --build ${CMAKE_BINARY_DIR})
  set_tests_properties(issue_770_tao_apps PROPERTIES
    TIMEOUT 1800
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
endif()
