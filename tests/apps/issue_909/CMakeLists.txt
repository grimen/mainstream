find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE909_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE909_SOURCE "${ISSUE909_REPO}/examples/nvidia/deepstream_tao_apps")
set(ISSUE909_FIXTURES "${ISSUE909_REPO}/tests/fixtures/issue_474")

add_test(NAME issue_909_source
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_source_contract.py" --repo
                 "${ISSUE909_REPO}")
add_test(NAME issue_909_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_oracle.py)
set_tests_properties(issue_909_source issue_909_oracle PROPERTIES TIMEOUT 30)

option(ISSUE_909_ENABLE_AMD "Register deepstream_tao_apps AMD acceptance" OFF)
if(ISSUE_909_ENABLE_AMD)
    if(NOT TARGET nvdsgst_meta OR NOT TARGET ms_cudart)
        message(FATAL_ERROR "ISSUE_909_ENABLE_AMD requires the mainstream src build with ms_cudart")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ISSUE909_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
    pkg_check_modules(ISSUE909_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
    pkg_check_modules(ISSUE909_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
    pkg_check_modules(ISSUE909_X11 REQUIRED IMPORTED_TARGET x11)
    pkg_check_modules(ISSUE909_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
    pkg_check_modules(ISSUE909_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

    set(ISSUE909_APPS "${ISSUE909_SOURCE}/apps")
    set(ISSUE909_INCLUDES "${ISSUE909_REPO}/includes" "${ISSUE909_REPO}/src/apps/common/includes"
                          "${ISSUE909_APPS}/tao_others/common")

    function(issue909_app target output)
        add_executable(${target} ${ARGN})
        set_source_files_properties(${ARGN} PROPERTIES COMPILE_FLAGS "-w")
        target_include_directories(${target} BEFORE PRIVATE ${ISSUE909_INCLUDES})
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
        target_compile_options(${target} PRIVATE -w)
        target_link_libraries(
            ${target}
            PRIVATE PkgConfig::ISSUE909_GST
                    PkgConfig::ISSUE909_YAML
                    nvdsgst_meta
                    nvds_meta
                    nvds_yml_parser
                    ms_cudart
                    m
                    ${CMAKE_DL_LIBS})
        set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}" LINKER_LANGUAGE CXX)
    endfunction()

    issue909_app(issue909_ds_tao_detection ds-tao-detection
                 "${ISSUE909_APPS}/tao_detection/deepstream_det_app.c")
    issue909_app(issue909_ds_tao_classifier ds-tao-classifier
                 "${ISSUE909_APPS}/tao_classifier/deepstream_clas_app.c")
    issue909_app(issue909_ds_tao_segmentation ds-tao-segmentation
                 "${ISSUE909_APPS}/tao_segmentation/deepstream_seg_app.c")
    set_source_files_properties(
        "${ISSUE909_APPS}/tao_detection/deepstream_det_app.c"
        "${ISSUE909_APPS}/tao_classifier/deepstream_clas_app.c"
        "${ISSUE909_APPS}/tao_segmentation/deepstream_seg_app.c" PROPERTIES LANGUAGE CXX)

    issue909_app(
        issue909_lpr
        deepstream-lpr-app
        "${ISSUE909_APPS}/tao_others/deepstream_lpr_app/deepstream_lpr_app.cpp"
        "${ISSUE909_APPS}/tao_others/deepstream_lpr_app/deepstream_nvdsanalytics_meta.cpp"
        "${ISSUE909_APPS}/tao_others/common/ds_yml_parse.cpp")
    target_link_libraries(issue909_lpr PRIVATE PkgConfig::ISSUE909_RTSP)

    issue909_app(
        issue909_pose
        deepstream-pose-classification-app
        "${ISSUE909_APPS}/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.cpp"
        "${ISSUE909_APPS}/tao_others/common/ds_yml_parse.cpp")
    target_link_libraries(issue909_pose PRIVATE PkgConfig::ISSUE909_RTSP PkgConfig::ISSUE909_X11
                                                PkgConfig::ISSUE909_JSON)

    file(GLOB ISSUE909_MDX_COMMON "${ISSUE909_REPO}/src/apps/common/src/*.c")
    file(GLOB ISSUE909_MDX_YAML "${ISSUE909_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
    issue909_app(
        issue909_mdx
        deepstream-mdx-perception-app
        "${ISSUE909_APPS}/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.c"
        "${ISSUE909_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
        "${ISSUE909_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
        "${ISSUE909_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
        ${ISSUE909_MDX_COMMON}
        ${ISSUE909_MDX_YAML}
        "${ISSUE909_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
        "${ISSUE909_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c")
    target_include_directories(
        issue909_mdx BEFORE PRIVATE "${ISSUE909_REPO}/src/apps/sample_apps/deepstream-app"
                                    "${ISSUE909_REPO}/src/gst-utils/gstnvdscustomhelper")
    target_link_libraries(
        issue909_mdx
        PRIVATE PkgConfig::ISSUE909_RTSP
                PkgConfig::ISSUE909_X11
                PkgConfig::ISSUE909_JSON
                PkgConfig::ISSUE909_CRYPTO
                nvds_logger
                nvds_msgbroker
                gst_helper
                gstelements_nvdssr)

    function(issue909_parser target output source)
        add_library(${target} SHARED "${source}")
        target_include_directories(${target} PRIVATE "${ISSUE909_REPO}/includes")
        target_compile_features(${target} PRIVATE cxx_std_17)
        set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}")
    endfunction()
    issue909_parser(issue909_seg_parser nvdsinfer_seg_open
                    "${ISSUE909_FIXTURES}/parsers/seg_open.cpp")
    issue909_parser(issue909_instance_parser nvdsinfer_instance_open
                    "${ISSUE909_FIXTURES}/parsers/instance_open.cpp")
    issue909_parser(
        issue909_lpr_parser
        nvdsinfer_lpr_open
        "${ISSUE909_APPS}/tao_others/deepstream_lpr_app/nvinfer_custom_lpr_parser/nvinfer_custom_lpr_parser.cpp"
    )
    issue909_parser(
        issue909_pose_parser
        nvdsinfer_pose_open
        "${ISSUE909_APPS}/tao_others/deepstream-pose-classification/infer_pose_classification_parser/infer_pose_classification_parser.cpp"
    )
    issue909_parser(issue909_postprocess postprocess_tao909
                    "${ISSUE909_FIXTURES}/parsers/postprocess_open.cpp")
    target_link_libraries(issue909_postprocess PRIVATE PkgConfig::ISSUE909_GST)
    target_include_directories(
        issue909_postprocess
        PRIVATE "${ISSUE909_REPO}/src/gst-plugins/gst-nvdspostprocess/includes")
    add_library(issue909_preprocess SHARED
                "${CMAKE_CURRENT_LIST_DIR}/../issue_474/preprocess_open.c")
    set_target_properties(issue909_preprocess PROPERTIES OUTPUT_NAME nvdspreprocess_tao909)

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
            NAME issue_909_${variant}
            COMMAND
                "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --variant
                ${variant} --bin-dir "${CMAKE_CURRENT_BINARY_DIR}" --lib-dir
                "${CMAKE_CURRENT_BINARY_DIR}" --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins"
                --build-root "${CMAKE_BINARY_DIR}")
        set_tests_properties(
            issue_909_${variant}
            PROPERTIES TIMEOUT
                       300
                       RUN_SERIAL
                       TRUE
                       LABELS
                       hardware
                       ENVIRONMENT
                       "ISSUE909_PYTHON=${Python3_EXECUTABLE}")
    endforeach()
endif()
