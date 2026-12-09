find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME occupancy_analytics_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_*.py)

option(OCCUPANCY_ANALYTICS_ENABLE_AMD "Register occupancy analytics AMD acceptance" OFF)
if(OCCUPANCY_ANALYTICS_ENABLE_AMD)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(
        OCCUPANCY_ANALYTICS_APP
        REQUIRED
        IMPORTED_TARGET
        gstreamer-1.0
        gstreamer-video-1.0
        x11
        json-glib-1.0)
    find_package(OpenSSL REQUIRED)
    get_filename_component(OCCUPANCY_ANALYTICS_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(OCCUPANCY_ANALYTICS_ROOT
        "${OCCUPANCY_ANALYTICS_REPO}/examples/nvidia/deepstream_reference_apps/legacy_apps/deepstream-occupancy-analytics"
    )
    file(GLOB OCCUPANCY_ANALYTICS_COMMON CONFIGURE_DEPENDS "${OCCUPANCY_ANALYTICS_REPO}/src/apps/common/src/*.c")
    file(GLOB OCCUPANCY_ANALYTICS_YAML CONFIGURE_DEPENDS
         "${OCCUPANCY_ANALYTICS_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")
    add_executable(
        occupancy_analytics_occupancy
        "${OCCUPANCY_ANALYTICS_ROOT}/deepstream_test5_app_main.c"
        "${OCCUPANCY_ANALYTICS_ROOT}/deepstream_nvdsanalytics_meta.cpp"
        "${OCCUPANCY_ANALYTICS_REPO}/src/apps/sample_apps/deepstream-test5/deepstream_utc.c"
        "${OCCUPANCY_ANALYTICS_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app.c"
        "${OCCUPANCY_ANALYTICS_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c"
        "${OCCUPANCY_ANALYTICS_REPO}/src/apps/sample_apps/deepstream-app/deepstream_app_config_parser_yaml.cpp"
        ${OCCUPANCY_ANALYTICS_COMMON}
        ${OCCUPANCY_ANALYTICS_YAML}
        "${OCCUPANCY_ANALYTICS_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c"
        "${OCCUPANCY_ANALYTICS_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.c"
        "${OCCUPANCY_ANALYTICS_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvmultiurisrcbincreator.cpp"
        "${OCCUPANCY_ANALYTICS_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp")
    target_include_directories(
        occupancy_analytics_occupancy
        PRIVATE "${OCCUPANCY_ANALYTICS_ROOT}/includes"
                "${OCCUPANCY_ANALYTICS_REPO}/src/apps/sample_apps/deepstream-test5"
                "${OCCUPANCY_ANALYTICS_REPO}/src/apps/sample_apps/deepstream-app"
                "${OCCUPANCY_ANALYTICS_REPO}/src/apps/common/includes"
                "${OCCUPANCY_ANALYTICS_REPO}/src/gst-utils/gstnvdscustomhelper"
                "${OCCUPANCY_ANALYTICS_REPO}/src/utils/nvds_msgapi/inc"
                "${OCCUPANCY_ANALYTICS_REPO}/includes")
    target_compile_definitions(occupancy_analytics_occupancy PRIVATE DS_VERSION_MAJOR=5 DS_VERSION_MINOR=1)
    target_link_libraries(
        occupancy_analytics_occupancy
        PRIVATE PkgConfig::OCCUPANCY_ANALYTICS_APP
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
        occupancy_analytics_occupancy
        PROPERTIES OUTPUT_NAME deepstream-test5-analytics
                   LINKER_LANGUAGE CXX
                   CXX_STANDARD 17)

    add_library(occupancy_analytics_detector SHARED occupancy_bbox_parser.cpp)
    target_include_directories(
        occupancy_analytics_detector BEFORE PRIVATE "${OCCUPANCY_ANALYTICS_REPO}/src/libs/gstelements/nvinfer"
                                          "${OCCUPANCY_ANALYTICS_REPO}/includes")
    target_compile_features(occupancy_analytics_detector PRIVATE cxx_std_17)

    add_library(occupancy_analytics_msg2p SHARED occupancy_msg2p.cpp)
    target_include_directories(
        occupancy_analytics_msg2p PRIVATE "${OCCUPANCY_ANALYTICS_ROOT}/includes" "${OCCUPANCY_ANALYTICS_REPO}/src/libs/nvmsgconv"
                                "${OCCUPANCY_ANALYTICS_REPO}/includes")
    target_link_libraries(occupancy_analytics_msg2p PRIVATE PkgConfig::OCCUPANCY_ANALYTICS_APP)

    add_test(
        NAME occupancy_analytics_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py" --app
            $<TARGET_FILE:occupancy_analytics_occupancy> --detector $<TARGET_FILE:occupancy_analytics_detector> --msg2p
            $<TARGET_FILE:occupancy_analytics_msg2p> --plugin-dir "${CMAKE_BINARY_DIR}/gst-plugins"
            --kafka-home /tmp/tracker_3d_multi_view-kafka/kafka_2.13-3.9.1)
    set_tests_properties(occupancy_analytics_amd_acceptance PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS
                                                             hardware)
endif()
