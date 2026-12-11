find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(SDK_APPS_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_test(NAME sdk_apps_source
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_source_contract.py" --repo
                 "${SDK_APPS_REPO}")
add_test(NAME sdk_apps_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                       "${CMAKE_CURRENT_LIST_DIR}" -p test_oracle.py)
set_tests_properties(sdk_apps_source sdk_apps_oracle PROPERTIES TIMEOUT 30)

option(SDK_APPS_ENABLE_AMD "Register all DeepStream SDK application acceptance tests" OFF)
if(SDK_APPS_ENABLE_AMD)
    if(NOT TARGET deepstream_test5_nvidia OR NOT TARGET yolo_deepstream_yolo_parser)
        message(
            FATAL_ERROR
                "SDK_APPS_ENABLE_AMD requires YOLO_DEEPSTREAM_ENABLE_AMD and the stock app targets")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDK_APPS_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    add_library(sdk_apps_test3_probe MODULE test3_probe.c)
    target_include_directories(sdk_apps_test3_probe PRIVATE "${SDK_APPS_REPO}/includes")
    target_link_libraries(sdk_apps_test3_probe PRIVATE PkgConfig::SDK_APPS_GST nvdsgst_meta
                                                       nvds_meta ${CMAKE_DL_LIBS})
    target_compile_options(sdk_apps_test3_probe PRIVATE -Wall -Wextra -Werror)
    set_target_properties(sdk_apps_test3_probe PROPERTIES PREFIX "")
    add_custom_target(
        sdk_apps_apps
        DEPENDS deepstream_app_nvidia
                deepstream_test5_nvidia
                yolo_deepstream_yolo_parser
                infer_tensor_meta_sample
                roi_preprocess_preprocess_app
                opencv_dsexample_opencv_app
                can_orientation_sample
                can_orientation_can_axis_customlib
                action_recognition_3d_action_app
                action_recognition_3d_meta_probe
                lidar_inference_lidar_app
                lidar_inference_datamap_probe
                deepstream_image_meta_test_host
                deepstream_transfer_learning_app_host
                deepstream-app
                triton_ensemble_runtime
                triton_yolo_parser
                triton_yolo_processor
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
                sdk_apps_test3_probe)

    file(READ "${SDK_APPS_REPO}/tests/fixtures/sdk_apps/catalog.json" SDK_APPS_CATALOG)
    string(JSON SDK_APPS_COUNT LENGTH "${SDK_APPS_CATALOG}" applications)
    math(EXPR SDK_APPS_LAST "${SDK_APPS_COUNT} - 1")
    foreach(index RANGE ${SDK_APPS_LAST})
        string(
            JSON
            app_id
            GET
            "${SDK_APPS_CATALOG}"
            applications
            ${index}
            id)
        string(
            JSON
            unsupported
            ERROR_VARIABLE
            no_blocker
            GET
            "${SDK_APPS_CATALOG}"
            applications
            ${index}
            unsupported_reason)
        if(unsupported)
            message(STATUS "SDK app ${app_id} unsupported: ${unsupported}")
        elseif(app_id STREQUAL "deepstream_app" OR app_id STREQUAL "deepstream_test5")
            if(app_id STREQUAL "deepstream_app")
                set(app_target deepstream_app_nvidia)
            else()
                set(app_target deepstream_test5_nvidia)
            endif()
            add_test(
                NAME sdk_apps_${app_id}
                COMMAND
                    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_yolo.py" --app-id
                    ${app_id} --app $<TARGET_FILE:${app_target}> --parser
                    $<TARGET_FILE:yolo_deepstream_yolo_parser> --plugin-dir
                    "${CMAKE_BINARY_DIR}/gst-plugins")
        elseif(app_id STREQUAL "deepstream_test3")
            add_test(
                NAME sdk_apps_deepstream_test3
                COMMAND
                    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_test3.py" --app
                    $<TARGET_FILE:deepstream_test3_host> --parser
                    $<TARGET_FILE:yolo_deepstream_yolo_parser> --plugin-dir
                    "${CMAKE_BINARY_DIR}/gst-plugins")
        else()
            add_test(NAME sdk_apps_${app_id}
                     COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
                             --app-id ${app_id} --build "${CMAKE_BINARY_DIR}")
        endif()
        if(NOT unsupported)
            set_tests_properties(sdk_apps_${app_id} PROPERTIES TIMEOUT 1900 RUN_SERIAL TRUE LABELS
                                                               hardware)
        endif()
        if(app_id STREQUAL "deepstream_test3")
            set_tests_properties(
                sdk_apps_deepstream_test3 PROPERTIES ENVIRONMENT
                                         "LD_PRELOAD=$<TARGET_FILE:sdk_apps_test3_probe>")
        endif()
    endforeach()
else()
    file(READ "${SDK_APPS_REPO}/tests/fixtures/sdk_apps/catalog.json" SDK_APPS_CATALOG)
    string(JSON SDK_APPS_COUNT LENGTH "${SDK_APPS_CATALOG}" applications)
    math(EXPR SDK_APPS_LAST "${SDK_APPS_COUNT} - 1")
    foreach(index RANGE ${SDK_APPS_LAST})
        string(JSON app_id GET "${SDK_APPS_CATALOG}" applications ${index} id)
        string(JSON unsupported ERROR_VARIABLE no_blocker GET "${SDK_APPS_CATALOG}" applications
               ${index} unsupported_reason)
        if(NOT unsupported)
            mainstream_opt_in_tests(SDK_APPS_ENABLE_AMD sdk_apps_${app_id})
        endif()
    endforeach()
endif()
