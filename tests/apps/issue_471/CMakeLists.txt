# Issue #471 AMD acceptance. The unmodified transfer-learning sources are
# compiled here and linked to libnvds_batch_jpegenc. CPU CI leaves this
# target and test unregistered. The runner sets HIP_VISIBLE_DEVICES=0
# only on the app child.
option(ISSUE_471_ENABLE_AMD "Register issue 471 AMD transfer-learning acceptance" OFF)
if(ISSUE_471_ENABLE_AMD AND TARGET nvds_batch_jpegenc AND TARGET gstnvinfer)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_package(PkgConfig REQUIRED)
    find_package(Threads REQUIRED)
    pkg_check_modules(ISSUE471_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
    pkg_check_modules(ISSUE471_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
    pkg_check_modules(ISSUE471_X11 REQUIRED IMPORTED_TARGET x11)
    pkg_check_modules(ISSUE471_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
    pkg_check_modules(ISSUE471_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

    get_filename_component(ISSUE471_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(ISSUE471_APP "${ISSUE471_REPO}/src/apps/sample_apps/deepstream-transfer-learning-app")
    set(ISSUE471_DSAPP "${ISSUE471_REPO}/src/apps/sample_apps/deepstream-app")
    file(GLOB ISSUE471_COMMON "${ISSUE471_REPO}/src/apps/common/src/*.c")

    set(ISSUE471_MAIN "${ISSUE471_APP}/deepstream_transfer_learning_app_main.cpp")
    set_source_files_properties(
        "${ISSUE471_MAIN}"
        PROPERTIES
            COMPILE_FLAGS
            "-w -include ${CMAKE_CURRENT_SOURCE_DIR}/buffer_map_compat.h")

    add_executable(
        deepstream_transfer_learning_app_host
        "${ISSUE471_MAIN}"
        "${ISSUE471_APP}/image_meta_consumer.cpp"
        "${ISSUE471_APP}/image_meta_producer.cpp"
        "${ISSUE471_APP}/capture_time_rules.cpp"
        "${ISSUE471_DSAPP}/deepstream_app.c"
        "${ISSUE471_DSAPP}/deepstream_app_config_parser.c"
        "${ISSUE471_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
        "${ISSUE471_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c"
        "${ISSUE471_REPO}/tests/libs/obj_encode/image_meta_buffer_compat.c"
        "${ISSUE471_REPO}/tests/apps/issue_474/amd_cuda_runtime_stub.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/nvds_version_stub.cpp"
        ${ISSUE471_COMMON})
    set_source_files_properties(${ISSUE471_COMMON} "${ISSUE471_DSAPP}/deepstream_app.c"
                                "${ISSUE471_DSAPP}/deepstream_app_config_parser.c"
                                PROPERTIES COMPILE_FLAGS "-w")
    target_include_directories(
        deepstream_transfer_learning_app_host
        BEFORE PRIVATE
        "${ISSUE471_REPO}/tests/libs/gstelements/eglsink/stubs"
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${ISSUE471_REPO}/includes"
        "${ISSUE471_REPO}/src/apps/common/includes"
        "${ISSUE471_DSAPP}"
        "${ISSUE471_APP}"
        "${ISSUE471_REPO}/src/gst-utils/gstnvdscustomhelper"
        "${ISSUE471_REPO}/src/libs/gstelements/mux")
    target_compile_features(deepstream_transfer_learning_app_host PRIVATE cxx_std_17)
    target_compile_definitions(
        deepstream_transfer_learning_app_host PRIVATE DS_VERSION_MINOR=0 DS_VERSION_MAJOR=5
                                                      _GNU_SOURCE)
    target_compile_options(deepstream_transfer_learning_app_host PRIVATE -w)
    target_link_libraries(
        deepstream_transfer_learning_app_host
        PRIVATE PkgConfig::ISSUE471_GST
                PkgConfig::ISSUE471_RTSP
                PkgConfig::ISSUE471_X11
                PkgConfig::ISSUE471_JSON
                PkgConfig::ISSUE471_CRYPTO
                nvds_batch_jpegenc
                nvbufsurface
                nvbufsurftransform
                nvdsgst_meta
                nvds_meta
                nvds_logger
                nvds_msgbroker
                gst_helper
                gstelements_nvdssr
                Threads::Threads
                m
                ${CMAKE_DL_LIBS})
    set_target_properties(
        deepstream_transfer_learning_app_host PROPERTIES OUTPUT_NAME deepstream-transfer-learning-app
                                                         LINKER_LANGUAGE CXX)
    add_dependencies(deepstream_transfer_learning_app_host gstnvinfer gstnvmultistream
                     gstnvvideoconvert gstnvv4l2dec)

    add_test(
        NAME issue_471_amd
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:deepstream_transfer_learning_app_host>" "${CMAKE_BINARY_DIR}/gst-plugins"
            "${ISSUE471_REPO}")
    set_tests_properties(
        issue_471_amd PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE LABELS hardware
                                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
