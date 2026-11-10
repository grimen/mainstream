find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_852_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)

option(ISSUE_852_ENABLE_AMD "Register occupancy analytics AMD acceptance" OFF)
if(ISSUE_852_ENABLE_AMD)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(
        ISSUE852_APP
        REQUIRED
        IMPORTED_TARGET
        gstreamer-1.0
        gstreamer-video-1.0
        x11
        json-glib-1.0)
    find_package(OpenSSL REQUIRED)
    get_filename_component(ISSUE852_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(ISSUE852_ROOT
        "${ISSUE852_REPO}/examples/nvidia/deepstream_reference_apps/legacy_apps/deepstream-occupancy-analytics"
    )
    file(GLOB ISSUE852_COMMON CONFIGURE_DEPENDS "${ISSUE852_REPO}/src/apps/common/src/*.c")
    file(GLOB ISSUE852_YAML CONFIGURE_DEPENDS
         "${ISSUE852_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
    add_executable(
        issue_852_occupancy
        "${ISSUE852_ROOT}/deepstream_test5_app_main.c"
        "${ISSUE852_ROOT}/deepstream_nvdsanalytics_meta.cpp"
        "${ISSUE852_REPO}/src/apps/sample_apps/deepstream-test5/deepstream_utc.c"
        "${ISSUE852_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
        "${ISSUE852_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
        "${ISSUE852_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
        ${ISSUE852_COMMON}
        ${ISSUE852_YAML}
        "${ISSUE852_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c"
        "${ISSUE852_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.c"
        "${ISSUE852_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvmultiurisrcbincreator.cpp"
        "${ISSUE852_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp")
    target_include_directories(
        issue_852_occupancy
        PRIVATE "${ISSUE852_ROOT}/includes"
                "${ISSUE852_REPO}/src/apps/sample_apps/deepstream-test5"
                "${ISSUE852_REPO}/src/apps/sample_apps/deepstream-app"
                "${ISSUE852_REPO}/src/apps/common/includes"
                "${ISSUE852_REPO}/src/gst-utils/gstnvdscustomhelper"
                "${ISSUE852_REPO}/src/utils/nvds_msgapi/inc"
                "${ISSUE852_REPO}/includes")
    target_compile_definitions(issue_852_occupancy PRIVATE DS_VERSION_MAJOR=5 DS_VERSION_MINOR=1)
    target_link_libraries(
        issue_852_occupancy
        PRIVATE PkgConfig::ISSUE852_APP
                nvdsgst_meta
                nvds_meta
                nvds_logger
                nvds_msgbroker
                gst_helper
                gstelements_nvdssr
                nvbufsurface
                nvbufsurftransform
                nvds_yml_parser
                nvds_rest_server
                ms_cudart
                OpenSSL::Crypto
                yaml-cpp
                gstrtspserver-1.0
                ${CMAKE_DL_LIBS}
                m)
    set_target_properties(
        issue_852_occupancy
        PROPERTIES OUTPUT_NAME deepstream-test5-analytics
                   LINKER_LANGUAGE CXX
                   CXX_STANDARD 17)

    add_library(issue_852_detector SHARED occupancy_bbox_parser.cpp)
    target_include_directories(
        issue_852_detector BEFORE PRIVATE "${ISSUE852_REPO}/src/libs/gstelements/nvinfer"
                                          "${ISSUE852_REPO}/includes")
    target_compile_features(issue_852_detector PRIVATE cxx_std_17)

    add_library(issue_852_msg2p SHARED occupancy_msg2p.cpp)
    target_include_directories(
        issue_852_msg2p PRIVATE "${ISSUE852_ROOT}/includes" "${ISSUE852_REPO}/src/libs/nvmsgconv"
                                "${ISSUE852_REPO}/includes")
    target_link_libraries(issue_852_msg2p PRIVATE PkgConfig::ISSUE852_APP)

    add_test(
        NAME issue_852_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --app
            $<TARGET_FILE:issue_852_occupancy> --detector $<TARGET_FILE:issue_852_detector> --msg2p
            $<TARGET_FILE:issue_852_msg2p> --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins"
            --kafka-home /tmp/issue468-kafka/kafka_2.13-3.9.1)
    set_tests_properties(issue_852_amd_acceptance PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS
                                                             hardware)
endif()
