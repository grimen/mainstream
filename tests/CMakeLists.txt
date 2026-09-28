# mainstream test tree (A0 scaffold + packet suites)
add_test(NAME scaffold_smoke COMMAND ${CMAKE_COMMAND} -E echo "scaffold ok")
# A0: NVIDIA build guide must stay in-tree (A7 #26 deleted these; #55 / #67)
set(_a0_build "${CMAKE_CURRENT_SOURCE_DIR}/../build")
add_test(NAME a0_build_guide COMMAND ${CMAKE_COMMAND} -E compare_files
         "${_a0_build}/BUILD.md" "${_a0_build}/BUILD.md")
add_test(NAME a0_build_script COMMAND ${CMAKE_COMMAND} -E compare_files
         "${_a0_build}/build.sh" "${_a0_build}/build.sh")
add_subdirectory(libs/nvds_meta)
add_subdirectory(libs/nvdsgst_meta)
add_subdirectory(libs/tracker/iou)
add_subdirectory(libs/tracker/sort)
add_subdirectory(libs/tracker/bytetrack)
add_subdirectory(libs/tracker/deepsort)
add_subdirectory(libs/tracker/nvdcf)
add_subdirectory(libs/tracker/masktracker)
add_subdirectory(libs/infer/providers/migraphx)
add_subdirectory(libs/gst_helper)
add_subdirectory(libs/surface)
add_subdirectory(libs/surftransform)
add_subdirectory(libs/mem_allocator)
add_subdirectory(libs/roi_gather)
add_subdirectory(libs/nvds_logger)
add_subdirectory(libs/fdmap)
add_subdirectory(libs/gstelements/videoconvert)
add_subdirectory(libs/gstelements/plugins)
add_subdirectory(libs/gstelements/mux)
add_subdirectory(libs/gstelements/osd)
add_subdirectory(libs/gstelements/v4l2enc)
add_subdirectory(libs/gstelements/v4l2dec)
add_subdirectory(libs/gstelements/urisrcbin)
add_subdirectory(libs/gstelements/multiurisrcbin)
add_subdirectory(libs/gstelements/dynamicsrcbin)
add_subdirectory(libs/gstelements/nvinfer)
add_subdirectory(libs/gstelements/nvinferserver)
add_subdirectory(libs/gstelements/nvtracker)
add_subdirectory(libs/gstelements/eglsink)
add_subdirectory(apps/sample_test1)
add_subdirectory(config_corpus)
add_subdirectory(goldens)
add_subdirectory(apps/nvinfer_e2e)
add_subdirectory(apps/pyds_lite_live)
add_subdirectory(apps/nvmsg_live)
add_subdirectory(libs/inferutils)
add_subdirectory(libs/analytics)
add_subdirectory(libs/gstelements/analytics)
add_subdirectory(libs/nvmsgconv)
add_subdirectory(libs/gstelements/msgconv)
add_subdirectory(libs/nvmsgbroker)
add_subdirectory(libs/gstelements/msgbroker)
add_subdirectory(models)
add_subdirectory(libs/yml_parser)
add_subdirectory(apps/test2_e2e)
add_subdirectory(apps/test3_multiuri)
add_subdirectory(apps/demuxer_static)
add_subdirectory(apps/test1_yml)
add_subdirectory(apps/pipeline_live)
add_subdirectory(apps/nvdsanalytics_live)
add_subdirectory(apps/fdmap_live)
add_subdirectory(apps/gst_va_dmabuf)
add_subdirectory(libs/gstelements/nvdspreprocess)
add_subdirectory(libs/gstelements/nvdspostprocess)
add_subdirectory(libs/gstelements/nvarguscamerasrc)
add_subdirectory(libs/gstelements/unixfd)
add_subdirectory(libs/gstelements/nvdsudp)
add_subdirectory(libs/gstelements/nvimage)
add_subdirectory(libs/nvds_otel)
add_subdirectory(libs/nvds_rest_server)
add_subdirectory(libs/nvdsnmos)
add_subdirectory(libs/gstelements/tiler)
add_subdirectory(libs/gstelements/metamux)
add_subdirectory(libs/gstelements/metautils)
add_subdirectory(libs/gstelements/blender)
add_subdirectory(libs/gstelements/segvisual)
add_subdirectory(libs/gstelements/dewarper)
add_subdirectory(libs/gstelements/nvdsxfer)
add_subdirectory(libs/gstelements/nvdsucx)
add_subdirectory(libs/gstelements/nvof)
add_subdirectory(libs/gstelements/nvvideotestsrc)
add_subdirectory(libs/nvimgcodec)
add_subdirectory(libs/gstelements/ds3d)
add_subdirectory(libs/cvcuda)
add_subdirectory(libs/gstelements/nvdssr)
add_subdirectory(apps/deepstream_app)
add_subdirectory(libs/gstelements/frameselector)
add_subdirectory(libs/gstelements/modelmux)
add_subdirectory(libs/gstelements/nvreplay)
add_subdirectory(libs/gstelements/videotemplate)
add_subdirectory(libs/gstelements/dsexample)
add_subdirectory(bindings)

# #446: unchanged upstream Python apps, fetched at a pinned SHA by cpu-ci.
# Local runs skip cleanly if DEEPSTREAM_PYTHON_APPS is absent.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    foreach(_sample RANGE 1 4)
        add_test(NAME deepstream_python_test${_sample}
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/bindings/run_pyds_upstream_samples.py
                         --build ${CMAKE_BINARY_DIR} --sample ${_sample})
        set_tests_properties(deepstream_python_test${_sample} PROPERTIES
            TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP")
    endforeach()
    # #446: one probe-output oracle for every remaining pinned Python app.
    # Hardware members skip until Main opts into the serial AMD test pass.
    foreach(_app IN ITEMS
            deepstream-test1-usbcam deepstream-test1-rtsp-out
            deepstream-imagedata-multistream deepstream-segmentation
            deepstream-ssd-parser deepstream-nvdsanalytics
            deepstream-opticalflow deepstream-demux-multi-in-multi-out
            deepstream-preprocess-test deepstream-custom-binding-test
            runtime_source_add_delete)
        add_test(NAME deepstream_python_${_app}
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/bindings/run_pyds_extended_samples.py
                         --build ${CMAKE_BINARY_DIR} --app ${_app})
        set_tests_properties(deepstream_python_${_app} PROPERTIES
            TIMEOUT 150 SKIP_REGULAR_EXPRESSION "^SKIP:"
            ENVIRONMENT
            "PYDS_ANALYTICS_PARSER=$<TARGET_FILE:pyds_analytics_parser>;PYDS_SUITE_FIXTURE=$<TARGET_FILE:pyds_suite_fixture>")
    endforeach()
endif()

add_subdirectory(apps/deepstream_testsr)
