# deepstream-test3 multi-URI (#282): same-shape graph, N URIs -> nvstreammux ->
# nvinfer (batch-size N, fixed-box parser) -> tiler -> convert -> osd -> sink.
find_package(PkgConfig REQUIRED)
pkg_check_modules(TEST3_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(TEST3_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME test3_nvmm_evidence_contract
         COMMAND ${Python3_EXECUTABLE} -m unittest -v test_nvmm_evidence.py)
set_tests_properties(test3_nvmm_evidence_contract PROPERTIES
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# Detector stand-in: DS custom bbox parser, one vehicle + one person per frame.
add_library(test3_fixed_bbox_parser SHARED test3_fixed_bbox_parser.cpp)
target_include_directories(test3_fixed_bbox_parser PRIVATE
                           ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer
                           ${TEST3_REPO_ROOT}/includes)
target_compile_options(test3_fixed_bbox_parser PRIVATE -Wall -Wextra -Werror
                       -Wno-missing-field-initializers -Wno-non-c-typedef-for-linkage)
set_target_properties(test3_fixed_bbox_parser PROPERTIES CXX_STANDARD 17
                      POSITION_INDEPENDENT_CODE ON)

add_executable(test_test3_multiuri test_test3_multiuri.c)
target_link_libraries(test_test3_multiuri PRIVATE PkgConfig::TEST3_GST nvds_yml_parser
                      nvdsgst_meta nvds_meta m ${CMAKE_DL_LIBS})
target_include_directories(test_test3_multiuri PRIVATE ${TEST3_REPO_ROOT}/includes)
target_compile_options(test_test3_multiuri PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_test3_multiuri PRIVATE
                           "TEST3_PARSER_LIB=\"$<TARGET_FILE:test3_fixed_bbox_parser>\"")
add_dependencies(test_test3_multiuri test3_fixed_bbox_parser gstnvvideoconvert gstnvmultistream
                 gstnvinfer gstnvdsosd gstnvmultistreamtiler gstnvurisrcbin gstnvmultiurisrcbin
                 gstnvv4l2dec gstnveglglessink)

foreach(_mode urisrcbin uridecodebin yml multiurisrcbin fileloop)
    add_test(NAME test3_multiuri_${_mode} COMMAND test_test3_multiuri ${_mode})
    set_tests_properties(test3_multiuri_${_mode} PROPERTIES
        TIMEOUT 120
        SKIP_REGULAR_EXPRESSION "(^|\n)SKIP: "
        ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
endforeach()
# Issue #545 acceptance runs on the primary RX 7900 XT, with strict hardware evidence.
if(EXISTS "/dev/dri/renderD128")
    set_property(TEST test3_multiuri_fileloop APPEND PROPERTY ENVIRONMENT
                 "MAINSTREAM_VA_RENDER_DEVICE=128" "MAINSTREAM_545_HARDWARE=1")
    set_tests_properties(test3_multiuri_fileloop PROPERTIES SKIP_REGULAR_EXPRESSION "")
endif()
add_test(NAME test3_multiuri_urisrcbin_4 COMMAND test_test3_multiuri urisrcbin 4)
set_tests_properties(test3_multiuri_urisrcbin_4 PROPERTIES
    TIMEOUT 120
    SKIP_REGULAR_EXPRESSION "(^|\n)SKIP: "
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_test(NAME test3_multiuri_urisrcbin_4_cpu_alias COMMAND test_test3_multiuri urisrcbin 4)
set_tests_properties(test3_multiuri_urisrcbin_4_cpu_alias PROPERTIES
    TIMEOUT 120
    SKIP_REGULAR_EXPRESSION "(^|\n)SKIP: "
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;MAINSTREAM_CPU_NVMM_ALIAS=1;TEST3_REQUIRE_CPU_ALIAS=1")

# Hardware gate: every source must keep VA decoder output in VAMemory.
foreach(_render_device 128 129)
    if(EXISTS "/dev/dri/renderD${_render_device}")
        add_test(NAME test3_multiuri_urisrcbin_4_va_${_render_device}
                 COMMAND test_test3_multiuri urisrcbin 4)
        set_tests_properties(test3_multiuri_urisrcbin_4_va_${_render_device} PROPERTIES
            TIMEOUT 120
            SKIP_REGULAR_EXPRESSION "(^|\n)SKIP: "
            ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;TEST3_REQUIRE_VA=1;MAINSTREAM_VA_RENDER_DEVICE=${_render_device}")
    endif()
endforeach()

# Unmodified upstream deepstream_test3_app.c (compiled as-is, -w: its warnings
# are NVIDIA's). Link-time stand-ins: the CPU CUDA runtime stub shared with
# test1/test2, and gst_nvmessage_standin.c (runtime has no gst_nvmessage_*).
# NvBufSurfaceGetDeviceInfo comes from the real nvbufsurface.
set(TEST3_APP ${TEST3_REPO_ROOT}/src/apps/sample_apps/deepstream-test3/deepstream_test3_app.c)
set(TEST3_CUDA_STUBS ${TEST3_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs)
set_source_files_properties(${TEST3_APP} PROPERTIES COMPILE_FLAGS "-w")
set_source_files_properties(gst_nvmessage_standin.c PROPERTIES
                            COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
add_executable(deepstream_test3_host ${TEST3_APP} ${TEST3_CUDA_STUBS}/cuda_runtime_stub.c
               gst_nvmessage_standin.c)
target_include_directories(deepstream_test3_host PRIVATE ${TEST3_CUDA_STUBS}
                           ${TEST3_REPO_ROOT}/includes)
target_link_libraries(deepstream_test3_host PRIVATE nvds_yml_parser nvdsgst_meta nvds_meta
                      nvbufsurface PkgConfig::TEST3_GST m)

# nvdslogger stand-in, own dir; the wrapper adds it only when the factory is missing.
pkg_check_modules(TEST3_GSTBASE REQUIRED IMPORTED_TARGET gstreamer-base-1.0)
add_library(gsttest3nvdsloggerstandin MODULE nvdslogger_standin.c)
target_link_libraries(gsttest3nvdsloggerstandin PRIVATE PkgConfig::TEST3_GSTBASE)
target_compile_options(gsttest3nvdsloggerstandin PRIVATE -Wall -Wextra -Werror)
set_target_properties(gsttest3nvdsloggerstandin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins-test3-standin)

add_custom_target(deepstream_test3_host_run_deps ALL
                  DEPENDS deepstream_test3_host test3_fixed_bbox_parser gsttest3nvdsloggerstandin
                          gstnvvideoconvert gstnvmultistream gstnvinfer gstnvdsosd
                          gstnvmultistreamtiler gstnvurisrcbin gstnvv4l2dec gstnveglglessink)

set(_test3_host_wrapper ${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_test3_host.sh)
foreach(_mode uri yml perf)
    add_test(NAME deepstream_test3_host_${_mode}
             COMMAND /bin/sh ${_test3_host_wrapper} ${_mode}
                     $<TARGET_FILE:deepstream_test3_host>
                     $<TARGET_FILE_DIR:gstnvvideoconvert>
                     $<TARGET_FILE:test3_fixed_bbox_parser>
                     ${TEST3_REPO_ROOT}/src/apps/sample_apps/deepstream-test3
                     ${CMAKE_BINARY_DIR}/gst-plugins-test3-standin)
    set_tests_properties(deepstream_test3_host_${_mode} PROPERTIES
        TIMEOUT 120
        SKIP_REGULAR_EXPRESSION "(^|\n)SKIP: ")
endforeach()
