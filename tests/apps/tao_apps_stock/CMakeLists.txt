# Unmodified tao_apps, linked to ms_cudart. No per-test CUDA or TensorRT stub.
if(TARGET nvdsgst_meta AND TARGET nvds_yml_parser AND TARGET gstnvinfer AND TARGET ms_cudart)
  find_package(PkgConfig REQUIRED)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  pkg_check_modules(TAO_APPS_STOCK_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
  pkg_check_modules(TAO_APPS_STOCK_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
  pkg_check_modules(TAO_APPS_STOCK_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
  pkg_check_modules(TAO_APPS_STOCK_X11 REQUIRED IMPORTED_TARGET x11)
  pkg_check_modules(TAO_APPS_STOCK_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
  pkg_check_modules(TAO_APPS_STOCK_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

  set(TAO_APPS_STOCK_REPO "${CMAKE_SOURCE_DIR}/..")
  set(TAO_APPS_STOCK_TAO "${TAO_APPS_STOCK_REPO}/src/apps/tao_apps/apps")
  set(TAO_APPS_STOCK_INCLUDES
    "${TAO_APPS_STOCK_REPO}/includes"
    "${TAO_APPS_STOCK_REPO}/src/apps/common/includes"
    "${TAO_APPS_STOCK_TAO}/tao_others/common")

  function(tao_apps_stock_app target output)
    add_executable(${target} ${ARGN})
    set_source_files_properties(${ARGN} PROPERTIES COMPILE_FLAGS "-w")
    target_include_directories(${target} BEFORE PRIVATE ${TAO_APPS_STOCK_INCLUDES})
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    target_compile_options(${target} PRIVATE -w)
    target_link_libraries(${target} PRIVATE
      ms_cudart PkgConfig::TAO_APPS_STOCK_GST PkgConfig::TAO_APPS_STOCK_YAML
      nvdsgst_meta nvds_meta nvds_yml_parser m ${CMAKE_DL_LIBS})
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}" LINKER_LANGUAGE CXX)
  endfunction()

  tao_apps_stock_app(tao_apps_stock_ds_tao_detection ds-tao-detection
    "${TAO_APPS_STOCK_TAO}/tao_detection/deepstream_det_app.c")
  tao_apps_stock_app(tao_apps_stock_ds_tao_classifier ds-tao-classifier
    "${TAO_APPS_STOCK_TAO}/tao_classifier/deepstream_clas_app.c")
  tao_apps_stock_app(tao_apps_stock_ds_tao_segmentation ds-tao-segmentation
    "${TAO_APPS_STOCK_TAO}/tao_segmentation/deepstream_seg_app.c")
  set_source_files_properties(
    "${TAO_APPS_STOCK_TAO}/tao_detection/deepstream_det_app.c"
    "${TAO_APPS_STOCK_TAO}/tao_classifier/deepstream_clas_app.c"
    "${TAO_APPS_STOCK_TAO}/tao_segmentation/deepstream_seg_app.c"
    PROPERTIES LANGUAGE CXX)

  tao_apps_stock_app(tao_apps_stock_lpr deepstream-lpr-app
    "${TAO_APPS_STOCK_TAO}/tao_others/deepstream_lpr_app/deepstream_lpr_app.cpp"
    "${TAO_APPS_STOCK_TAO}/tao_others/deepstream_lpr_app/deepstream_nvdsanalytics_meta.cpp"
    "${TAO_APPS_STOCK_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(tao_apps_stock_lpr PRIVATE PkgConfig::TAO_APPS_STOCK_RTSP)

  tao_apps_stock_app(tao_apps_stock_pose deepstream-pose-classification-app
    "${TAO_APPS_STOCK_TAO}/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.cpp"
    "${TAO_APPS_STOCK_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(tao_apps_stock_pose PRIVATE PkgConfig::TAO_APPS_STOCK_RTSP PkgConfig::TAO_APPS_STOCK_X11
                        PkgConfig::TAO_APPS_STOCK_JSON)

  file(GLOB TAO_APPS_STOCK_MDX_COMMON "${TAO_APPS_STOCK_REPO}/src/apps/common/src/*.c")
  file(GLOB TAO_APPS_STOCK_MDX_YAML "${TAO_APPS_STOCK_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
  tao_apps_stock_app(tao_apps_stock_mdx deepstream-mdx-perception-app
    "${TAO_APPS_STOCK_TAO}/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.c"
    "${TAO_APPS_STOCK_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
    "${TAO_APPS_STOCK_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
    "${TAO_APPS_STOCK_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
    ${TAO_APPS_STOCK_MDX_COMMON}
    ${TAO_APPS_STOCK_MDX_YAML}
    "${TAO_APPS_STOCK_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
    "${TAO_APPS_STOCK_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c")
  target_include_directories(tao_apps_stock_mdx BEFORE PRIVATE
    "${TAO_APPS_STOCK_REPO}/src/apps/sample_apps/deepstream-app"
    "${TAO_APPS_STOCK_REPO}/src/gst-utils/gstnvdscustomhelper")
  target_link_libraries(tao_apps_stock_mdx PRIVATE
    PkgConfig::TAO_APPS_STOCK_RTSP PkgConfig::TAO_APPS_STOCK_X11 PkgConfig::TAO_APPS_STOCK_JSON
    PkgConfig::TAO_APPS_STOCK_CRYPTO nvds_logger nvds_msgbroker gst_helper gstelements_nvdssr)

  add_test(NAME tao_apps_stock_tao_apps
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_tao_apps.py
            --repo ${CMAKE_SOURCE_DIR}/..
            --build ${CMAKE_BINARY_DIR})
  set_tests_properties(tao_apps_stock_tao_apps PROPERTIES
    LABELS hardware
    TIMEOUT 1800
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
endif()
