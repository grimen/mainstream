find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(TAO_APPS_CATALOG_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TAO_APPS_CATALOG_SOURCE "${TAO_APPS_CATALOG_REPO}/examples/nvidia/deepstream_tao_apps")
set(TAO_APPS_CATALOG_FIXTURES "${TAO_APPS_CATALOG_REPO}/tests/fixtures/tao_app_suite")

add_test(NAME tao_apps_catalog_source
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_source_contract.py" --repo
                 "${TAO_APPS_CATALOG_REPO}")
add_test(NAME tao_apps_catalog_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_oracle.py)
set_tests_properties(tao_apps_catalog_source tao_apps_catalog_oracle PROPERTIES TIMEOUT 30)

option(TAO_APPS_CATALOG_ENABLE_AMD "Register deepstream_tao_apps AMD acceptance" OFF)
if(TAO_APPS_CATALOG_ENABLE_AMD)
    if(NOT TARGET nvdsgst_meta OR NOT TARGET ms_cudart)
        message(FATAL_ERROR "TAO_APPS_CATALOG_ENABLE_AMD requires the mainstream src build with ms_cudart")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(TAO_APPS_CATALOG_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
    pkg_check_modules(TAO_APPS_CATALOG_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
    pkg_check_modules(TAO_APPS_CATALOG_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
    pkg_check_modules(TAO_APPS_CATALOG_X11 REQUIRED IMPORTED_TARGET x11)
    pkg_check_modules(TAO_APPS_CATALOG_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
    pkg_check_modules(TAO_APPS_CATALOG_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

    set(TAO_APPS_CATALOG_APPS "${TAO_APPS_CATALOG_SOURCE}/apps")
    set(TAO_APPS_CATALOG_INCLUDES "${TAO_APPS_CATALOG_REPO}/includes" "${TAO_APPS_CATALOG_REPO}/src/apps/common/includes"
                          "${TAO_APPS_CATALOG_APPS}/tao_others/common")

    function(tao_apps_catalog_app target output)
        add_executable(${target} ${ARGN})
        set_source_files_properties(${ARGN} PROPERTIES COMPILE_FLAGS "-w")
        target_include_directories(${target} BEFORE PRIVATE ${TAO_APPS_CATALOG_INCLUDES})
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
        target_compile_options(${target} PRIVATE -w)
        target_link_libraries(
            ${target}
            PRIVATE PkgConfig::TAO_APPS_CATALOG_GST
                    PkgConfig::TAO_APPS_CATALOG_YAML
                    nvdsgst_meta
                    nvds_meta
                    nvds_yml_parser
                    ms_cudart
                    m
                    ${CMAKE_DL_LIBS})
        set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}" LINKER_LANGUAGE CXX)
    endfunction()

    tao_apps_catalog_app(tao_apps_catalog_ds_tao_detection ds-tao-detection
                 "${TAO_APPS_CATALOG_APPS}/tao_detection/deepstream_det_app.c")
    tao_apps_catalog_app(tao_apps_catalog_ds_tao_classifier ds-tao-classifier
                 "${TAO_APPS_CATALOG_APPS}/tao_classifier/deepstream_clas_app.c")
    tao_apps_catalog_app(tao_apps_catalog_ds_tao_segmentation ds-tao-segmentation
                 "${TAO_APPS_CATALOG_APPS}/tao_segmentation/deepstream_seg_app.c")
    set_source_files_properties(
        "${TAO_APPS_CATALOG_APPS}/tao_detection/deepstream_det_app.c"
        "${TAO_APPS_CATALOG_APPS}/tao_classifier/deepstream_clas_app.c"
        "${TAO_APPS_CATALOG_APPS}/tao_segmentation/deepstream_seg_app.c" PROPERTIES LANGUAGE CXX)

    tao_apps_catalog_app(
        tao_apps_catalog_lpr
        deepstream-lpr-app
        "${TAO_APPS_CATALOG_APPS}/tao_others/deepstream_lpr_app/deepstream_lpr_app.cpp"
        "${TAO_APPS_CATALOG_APPS}/tao_others/deepstream_lpr_app/deepstream_nvdsanalytics_meta.cpp"
        "${TAO_APPS_CATALOG_APPS}/tao_others/common/ds_yml_parse.cpp")
    target_link_libraries(tao_apps_catalog_lpr PRIVATE PkgConfig::TAO_APPS_CATALOG_RTSP)

    tao_apps_catalog_app(
        tao_apps_catalog_pose
        deepstream-pose-classification-app
        "${TAO_APPS_CATALOG_APPS}/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.cpp"
        "${TAO_APPS_CATALOG_APPS}/tao_others/common/ds_yml_parse.cpp")
    target_link_libraries(tao_apps_catalog_pose PRIVATE PkgConfig::TAO_APPS_CATALOG_RTSP PkgConfig::TAO_APPS_CATALOG_X11
                                                PkgConfig::TAO_APPS_CATALOG_JSON)

    file(GLOB TAO_APPS_CATALOG_MDX_COMMON "${TAO_APPS_CATALOG_REPO}/src/apps/common/src/*.c")
    file(GLOB TAO_APPS_CATALOG_MDX_YAML "${TAO_APPS_CATALOG_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
    tao_apps_catalog_app(
        tao_apps_catalog_mdx
        deepstream-mdx-perception-app
        "${TAO_APPS_CATALOG_APPS}/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.c"
        "${TAO_APPS_CATALOG_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
        "${TAO_APPS_CATALOG_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
        "${TAO_APPS_CATALOG_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
        ${TAO_APPS_CATALOG_MDX_COMMON}
        ${TAO_APPS_CATALOG_MDX_YAML}
        "${TAO_APPS_CATALOG_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
        "${TAO_APPS_CATALOG_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c")
    target_include_directories(
        tao_apps_catalog_mdx BEFORE PRIVATE "${TAO_APPS_CATALOG_REPO}/src/apps/sample_apps/deepstream-app"
                                    "${TAO_APPS_CATALOG_REPO}/src/gst-utils/gstnvdscustomhelper")
    target_link_libraries(
        tao_apps_catalog_mdx
        PRIVATE PkgConfig::TAO_APPS_CATALOG_RTSP
                PkgConfig::TAO_APPS_CATALOG_X11
                PkgConfig::TAO_APPS_CATALOG_JSON
                PkgConfig::TAO_APPS_CATALOG_CRYPTO
                nvds_logger
                nvds_msgbroker
                gst_helper
                gstelements_nvdssr)

    function(tao_apps_catalog_parser target output source)
        add_library(${target} SHARED "${source}")
        target_include_directories(${target} PRIVATE "${TAO_APPS_CATALOG_REPO}/includes")
        target_compile_features(${target} PRIVATE cxx_std_17)
        set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}")
    endfunction()
    tao_apps_catalog_parser(tao_apps_catalog_seg_parser nvdsinfer_seg_open
                    "${TAO_APPS_CATALOG_FIXTURES}/parsers/seg_open.cpp")
    tao_apps_catalog_parser(tao_apps_catalog_instance_parser nvdsinfer_instance_open
                    "${TAO_APPS_CATALOG_FIXTURES}/parsers/instance_open.cpp")
    tao_apps_catalog_parser(
        tao_apps_catalog_lpr_parser
        nvdsinfer_lpr_open
        "${TAO_APPS_CATALOG_APPS}/tao_others/deepstream_lpr_app/nvinfer_custom_lpr_parser/nvinfer_custom_lpr_parser.cpp"
    )
    tao_apps_catalog_parser(
        tao_apps_catalog_pose_parser
        nvdsinfer_pose_open
        "${TAO_APPS_CATALOG_APPS}/tao_others/deepstream-pose-classification/infer_pose_classification_parser/infer_pose_classification_parser.cpp"
    )
    tao_apps_catalog_parser(tao_apps_catalog_postprocess postprocess_tao909
                    "${TAO_APPS_CATALOG_FIXTURES}/parsers/postprocess_open.cpp")
    target_link_libraries(tao_apps_catalog_postprocess PRIVATE PkgConfig::TAO_APPS_CATALOG_GST)
    target_include_directories(
        tao_apps_catalog_postprocess
        PRIVATE "${TAO_APPS_CATALOG_REPO}/src/gst-plugins/gst-nvdspostprocess/includes")
    add_library(tao_apps_catalog_preprocess SHARED
                "${CMAKE_CURRENT_LIST_DIR}/../tao_app_suite/preprocess_open.c")
    set_target_properties(tao_apps_catalog_preprocess PROPERTIES OUTPUT_NAME nvdspreprocess_tao909)

    foreach(
        variant IN
        ITEMS c_classifier
              c_detection
              c_segmentation
              c_mdx
              c_pose
              c_lpr
              py_detection
              py_instance
              py_segmentation
              py_mdx
              py_pose
              py_lpr)
        add_test(
            NAME tao_apps_catalog_${variant}
            COMMAND
                "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --variant
                ${variant} --bin-dir "${CMAKE_CURRENT_BINARY_DIR}" --lib-dir
                "${CMAKE_CURRENT_BINARY_DIR}" --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins"
                --build-root "${CMAKE_BINARY_DIR}")
        set_tests_properties(
            tao_apps_catalog_${variant}
            PROPERTIES TIMEOUT
                       300
                       RUN_SERIAL
                       TRUE
                       LABELS
                       hardware
                       ENVIRONMENT
                       "TAO_APPS_CATALOG_PYTHON=${Python3_EXECUTABLE}")
    endforeach()
endif()
