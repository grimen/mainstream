if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.18)
  project(issue474_cpu_contract NONE)
  enable_testing()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE474_REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
foreach(variant IN ITEMS
  c_detection c_classifier c_segmentation c_mdx c_nvocdr c_pose
  c_preprocessing c_lpr py_detection py_instance_segmentation
  py_segmentation py_mdx py_nvocdr py_pose py_lpr)
  add_test(NAME issue474_${variant}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_variant.py --variant ${variant})
  set_tests_properties(issue474_${variant} PROPERTIES
    SKIP_RETURN_CODE 77
    WORKING_DIRECTORY "${ISSUE474_REPO}")
endforeach()
add_test(NAME issue474_contract
  COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR} -p test_contract.py)
set_tests_properties(issue474_contract PROPERTIES WORKING_DIRECTORY "${ISSUE474_REPO}")

# Unmodified TAO apps, linked to mainstream instead of /opt/nvidia.
if(TARGET nvdsgst_meta AND TARGET nvds_yml_parser AND TARGET gstnvinfer)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(ISSUE474_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
  pkg_check_modules(ISSUE474_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
  pkg_check_modules(ISSUE474_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
  pkg_check_modules(ISSUE474_X11 REQUIRED IMPORTED_TARGET x11)
  pkg_check_modules(ISSUE474_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
  pkg_check_modules(ISSUE474_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

  set(ISSUE474_TAO "${ISSUE474_REPO}/src/apps/tao_apps/apps")
  set(ISSUE474_INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${ISSUE474_REPO}/includes"
    "${ISSUE474_REPO}/src/apps/common/includes"
    "${ISSUE474_TAO}/tao_others/common")

  set(ISSUE474_PREPROCESS_SO "${ISSUE474_REPO}/tests/fixtures/issue_474/libnvdspreprocess_tao474.so")
  add_custom_command(
    OUTPUT "${ISSUE474_PREPROCESS_SO}"
    COMMAND /usr/bin/gcc -shared -fPIC -O2
            -o "${ISSUE474_PREPROCESS_SO}"
            "${CMAKE_CURRENT_SOURCE_DIR}/preprocess_open.c"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/preprocess_open.c"
    VERBATIM)
  add_custom_target(issue474_preprocess_so DEPENDS "${ISSUE474_PREPROCESS_SO}")

  function(issue474_app target output)
    add_executable(${target} ${ARGN} "${CMAKE_CURRENT_SOURCE_DIR}/amd_cuda_runtime_stub.cpp")
    set_source_files_properties(${ARGN} PROPERTIES COMPILE_FLAGS "-w")
    target_include_directories(${target} BEFORE PRIVATE ${ISSUE474_INCLUDES})
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    target_compile_options(${target} PRIVATE -w)
    target_link_libraries(${target} PRIVATE
      PkgConfig::ISSUE474_GST PkgConfig::ISSUE474_YAML
      nvdsgst_meta nvds_meta nvds_yml_parser m ${CMAKE_DL_LIBS})
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}" LINKER_LANGUAGE CXX)
  endfunction()

  issue474_app(issue474_ds_tao_detection ds-tao-detection
    "${ISSUE474_TAO}/tao_detection/deepstream_det_app.c")
  issue474_app(issue474_ds_tao_classifier ds-tao-classifier
    "${ISSUE474_TAO}/tao_classifier/deepstream_clas_app.c")
  issue474_app(issue474_ds_tao_segmentation ds-tao-segmentation
    "${ISSUE474_TAO}/tao_segmentation/deepstream_seg_app.c")
  set_source_files_properties(
    "${ISSUE474_TAO}/tao_detection/deepstream_det_app.c"
    "${ISSUE474_TAO}/tao_classifier/deepstream_clas_app.c"
    "${ISSUE474_TAO}/tao_segmentation/deepstream_seg_app.c"
    PROPERTIES LANGUAGE CXX)


  issue474_app(issue474_lpr deepstream-lpr-app
    "${ISSUE474_TAO}/tao_others/deepstream_lpr_app/deepstream_lpr_app.cpp"
    "${ISSUE474_TAO}/tao_others/deepstream_lpr_app/deepstream_nvdsanalytics_meta.cpp"
    "${ISSUE474_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(issue474_lpr PRIVATE PkgConfig::ISSUE474_RTSP)

  issue474_app(issue474_pose deepstream-pose-classification-app
    "${ISSUE474_TAO}/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.cpp"
    "${ISSUE474_TAO}/tao_others/common/ds_yml_parse.cpp")
  target_link_libraries(issue474_pose PRIVATE PkgConfig::ISSUE474_RTSP PkgConfig::ISSUE474_X11
                        PkgConfig::ISSUE474_JSON)

  file(GLOB ISSUE474_MDX_COMMON "${ISSUE474_REPO}/src/apps/common/src/*.c")
  file(GLOB ISSUE474_MDX_YAML "${ISSUE474_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
  issue474_app(issue474_mdx deepstream-mdx-perception-app
    "${ISSUE474_TAO}/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.c"
    "${ISSUE474_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
    "${ISSUE474_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
    "${ISSUE474_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
    ${ISSUE474_MDX_COMMON}
    ${ISSUE474_MDX_YAML}
    "${ISSUE474_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
    "${ISSUE474_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c")
  target_include_directories(issue474_mdx BEFORE PRIVATE
    "${ISSUE474_REPO}/src/apps/sample_apps/deepstream-app"
    "${ISSUE474_REPO}/src/gst-utils/gstnvdscustomhelper")
  target_link_libraries(issue474_mdx PRIVATE
    PkgConfig::ISSUE474_RTSP PkgConfig::ISSUE474_X11 PkgConfig::ISSUE474_JSON
    PkgConfig::ISSUE474_CRYPTO nvds_logger nvds_msgbroker gst_helper gstelements_nvdssr)


  foreach(issue474_bin IN ITEMS
      issue474_ds_tao_detection issue474_ds_tao_classifier issue474_ds_tao_segmentation
      issue474_lpr issue474_pose issue474_mdx)
    add_dependencies(${issue474_bin} issue474_preprocess_so
      gstnvmultistream gstnvinfer gstnvdsosd gstnvmultistreamtiler
      gstnvvideoconvert gstnvurisrcbin gstnvv4l2dec gstnvv4l2enc gstnveglglessink
      gstnvtracker gstnvdslogger gstnvdspreprocess gstnvdspostprocess
      gstnvdsanalytics gstnvsegvisual)

  endforeach()
endif()


