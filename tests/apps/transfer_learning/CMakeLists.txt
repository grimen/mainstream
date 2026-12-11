# AMD acceptance. The unmodified transfer-learning sources are compiled here and linked
# to libnvds_batch_jpegenc. CPU CI leaves this target and test unregistered. The runner sets
# HIP_VISIBLE_DEVICES=0 only on the app child.
option(TRANSFER_LEARNING_ENABLE_AMD "Register AMD transfer-learning acceptance" OFF)
if(TRANSFER_LEARNING_ENABLE_AMD
   AND TARGET nvds_batch_jpegenc
   AND TARGET gstnvinfer)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_package(PkgConfig REQUIRED)
    find_package(Threads REQUIRED)
    pkg_check_modules(TRANSFER_LEARNING_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
    pkg_check_modules(TRANSFER_LEARNING_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
    pkg_check_modules(TRANSFER_LEARNING_X11 REQUIRED IMPORTED_TARGET x11)
    pkg_check_modules(TRANSFER_LEARNING_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
    pkg_check_modules(TRANSFER_LEARNING_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

    get_filename_component(TRANSFER_LEARNING_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(TRANSFER_LEARNING_APP "${TRANSFER_LEARNING_REPO}/src/apps/sample_apps/deepstream-transfer-learning-app")
    set(TRANSFER_LEARNING_DSAPP "${TRANSFER_LEARNING_REPO}/src/apps/sample_apps/deepstream-app")
    file(GLOB TRANSFER_LEARNING_COMMON "${TRANSFER_LEARNING_REPO}/src/apps/common/src/*.c")

    set(TRANSFER_LEARNING_MAIN "${TRANSFER_LEARNING_APP}/deepstream_transfer_learning_app_main.cpp")
    set_source_files_properties(
        "${TRANSFER_LEARNING_MAIN}" PROPERTIES COMPILE_FLAGS
                                      "-w -include ${CMAKE_CURRENT_SOURCE_DIR}/buffer_map_compat.h")

    add_executable(
        deepstream_transfer_learning_app_host
        "${TRANSFER_LEARNING_MAIN}"
        "${TRANSFER_LEARNING_APP}/image_meta_consumer.cpp"
        "${TRANSFER_LEARNING_APP}/image_meta_producer.cpp"
        "${TRANSFER_LEARNING_APP}/capture_time_rules.cpp"
        "${TRANSFER_LEARNING_DSAPP}/deepstream_app.c"
        "${TRANSFER_LEARNING_DSAPP}/deepstream_app_config_parser.c"
        "${TRANSFER_LEARNING_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
        "${TRANSFER_LEARNING_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c"
        "${TRANSFER_LEARNING_REPO}/tests/libs/obj_encode/image_meta_buffer_compat.c"
        "${TRANSFER_LEARNING_REPO}/tests/apps/app_test5_mains/nvds_version.c"
        ${TRANSFER_LEARNING_COMMON})
    set_source_files_properties(
        ${TRANSFER_LEARNING_COMMON} "${TRANSFER_LEARNING_DSAPP}/deepstream_app.c"
        "${TRANSFER_LEARNING_DSAPP}/deepstream_app_config_parser.c" PROPERTIES COMPILE_FLAGS "-w")
    target_include_directories(
        deepstream_transfer_learning_app_host BEFORE
        PRIVATE "${TRANSFER_LEARNING_REPO}/tests/libs/gstelements/eglsink/stubs"
                "${CMAKE_CURRENT_SOURCE_DIR}"
                "${TRANSFER_LEARNING_REPO}/includes"
                "${TRANSFER_LEARNING_REPO}/src/apps/common/includes"
                "${TRANSFER_LEARNING_DSAPP}"
                "${TRANSFER_LEARNING_APP}"
                "${TRANSFER_LEARNING_REPO}/src/gst-utils/gstnvdscustomhelper"
                "${TRANSFER_LEARNING_REPO}/src/libs/gstelements/mux")
    target_compile_features(deepstream_transfer_learning_app_host PRIVATE cxx_std_17)
    target_compile_definitions(deepstream_transfer_learning_app_host
                               PRIVATE DS_VERSION_MINOR=0 DS_VERSION_MAJOR=5 _GNU_SOURCE)
    target_compile_options(deepstream_transfer_learning_app_host PRIVATE -w)
    target_link_libraries(
        deepstream_transfer_learning_app_host
        PRIVATE PkgConfig::TRANSFER_LEARNING_GST
                PkgConfig::TRANSFER_LEARNING_RTSP
                PkgConfig::TRANSFER_LEARNING_X11
                PkgConfig::TRANSFER_LEARNING_JSON
                PkgConfig::TRANSFER_LEARNING_CRYPTO
                nvds_batch_jpegenc
                nvbufsurface
                nvbufsurftransform
                nvdsgst_meta
                nvds_meta
                nvds_logger
                nvds_msgbroker
                gst_helper
                gstelements_nvdssr
                ms_cudart
                Threads::Threads
                m
                ${CMAKE_DL_LIBS})
    set_target_properties(
        deepstream_transfer_learning_app_host
        PROPERTIES OUTPUT_NAME deepstream-transfer-learning-app LINKER_LANGUAGE CXX)
    add_dependencies(deepstream_transfer_learning_app_host gstnvinfer gstnvmultistream
                     gstnvvideoconvert gstnvv4l2dec)

    add_test(
        NAME transfer_learning_amd
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:deepstream_transfer_learning_app_host>"
            "${CMAKE_BINARY_DIR}/gst-plugins" "${TRANSFER_LEARNING_REPO}")
    set_tests_properties(
        transfer_learning_amd
        PROPERTIES TIMEOUT
                   300
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   WORKING_DIRECTORY
                   "${CMAKE_CURRENT_SOURCE_DIR}")
else()
    mainstream_opt_in_tests(TRANSFER_LEARNING_ENABLE_AMD transfer_learning_amd)
endif()
