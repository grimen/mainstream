find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE905_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME issue_905_source
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_source_contract.py" --repo
                 "${ISSUE905_REPO}")
add_test(NAME issue_905_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_oracle.py)
set_tests_properties(issue_905_source issue_905_oracle PROPERTIES TIMEOUT 30)

option(ISSUE_905_ENABLE_AMD "Register all DeepStream SDK application acceptance tests" OFF)
if(ISSUE_905_ENABLE_AMD)
    if(NOT TARGET deepstream_test5_nvidia OR NOT TARGET issue_908_yolo_parser)
        message(
            FATAL_ERROR
                "ISSUE_905_ENABLE_AMD requires ISSUE_908_ENABLE_AMD and the stock app targets")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ISSUE905_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    add_library(issue905_test3_probe MODULE test3_probe.c)
    target_include_directories(issue905_test3_probe PRIVATE "${ISSUE905_REPO}/includes")
    target_link_libraries(issue905_test3_probe PRIVATE PkgConfig::ISSUE905_GST nvdsgst_meta
                                                       nvds_meta ${CMAKE_DL_LIBS})
    target_compile_options(issue905_test3_probe PRIVATE -Wall -Wextra -Werror)
    set_target_properties(issue905_test3_probe PROPERTIES PREFIX "")
    add_custom_target(
        issue905_apps
        DEPENDS deepstream_app_nvidia
                deepstream_test5_nvidia
                issue_908_yolo_parser
                issue_452_sample
                issue_453_preprocess_app
                issue_455_opencv_app
                issue456_sample
                issue456_can_axis_customlib
                issue_457_action_app
                issue_457_meta_probe
                issue458_lidar_app
                issue458_datamap_probe
                deepstream_image_meta_test_host
                deepstream_transfer_learning_app_host
                deepstream-app
                issue459_runtime
                issue460_parser
                issue460_processor
                deepstream_nmos_sample
                deepstream_server_host
                deepstream_appsrc_test_host_run_deps
                deepstream_demuxer_dynamic_run_deps
                deepstream_demuxer_static_run_deps
                deepstream_gst_metadata_host
                deepstream_test1_host_run_deps
                deepstream_test2_host_run_deps
                deepstream_test3_host_run_deps
                deepstream_test4_host_run_deps
                deepstream_testsr_host
                deepstream_user_metadata_host_run_deps
                deepstream_ucx_test_host
                ucx_sample_contract_meta
                deepstream_dynamicsrcbin_sample
                deepstream_nvdsanalytics_host_run_deps
                gstnvdsvideotemplate
                gstnvdewarper
                gstnvimage
                gstnvof
                gstnvunixfd
                gstnvdslogger
                issue905_test3_probe)

    file(READ "${ISSUE905_REPO}/tests/fixtures/issue_905/catalog.json" ISSUE905_CATALOG)
    string(JSON ISSUE905_COUNT LENGTH "${ISSUE905_CATALOG}" applications)
    math(EXPR ISSUE905_LAST "${ISSUE905_COUNT} - 1")
    foreach(index RANGE ${ISSUE905_LAST})
        string(
            JSON
            issue
            GET
            "${ISSUE905_CATALOG}"
            applications
            ${index}
            issue)
        string(
            JSON
            unsupported
            ERROR_VARIABLE
            no_blocker
            GET
            "${ISSUE905_CATALOG}"
            applications
            ${index}
            unsupported_reason)
        if(unsupported)
            message(STATUS "SDK app #${issue} unsupported: ${unsupported}")
        elseif(issue EQUAL 809 OR issue EQUAL 834)
            if(issue EQUAL 809)
                set(app_target deepstream_app_nvidia)
            else()
                set(app_target deepstream_test5_nvidia)
            endif()
            add_test(
                NAME issue_905_${issue}
                COMMAND
                    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_yolo.py" --issue
                    ${issue} --app $<TARGET_FILE:${app_target}> --parser
                    $<TARGET_FILE:issue_908_yolo_parser> --plugin-dir
                    "${CMAKE_BINARY_DIR}/gst-plugins")
        elseif(issue EQUAL 832)
            add_test(
                NAME issue_905_832
                COMMAND
                    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_test3.py" --app
                    $<TARGET_FILE:deepstream_test3_host> --parser
                    $<TARGET_FILE:issue_908_yolo_parser> --plugin-dir
                    "${CMAKE_BINARY_DIR}/gst-plugins")
        else()
            add_test(NAME issue_905_${issue}
                     COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
                             --issue ${issue} --build "${CMAKE_BINARY_DIR}")
        endif()
        if(NOT unsupported)
            set_tests_properties(issue_905_${issue} PROPERTIES TIMEOUT 1900 RUN_SERIAL TRUE LABELS
                                                               hardware)
        endif()
        if(issue EQUAL 832)
            set_tests_properties(
                issue_905_832 PROPERTIES ENVIRONMENT
                                         "LD_PRELOAD=$<TARGET_FILE:issue905_test3_probe>")
        endif()
    endforeach()
endif()
