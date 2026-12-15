get_filename_component(NVINFER_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

add_executable(test_nvinfer_preprocess_meta test_nvinfer_preprocess_meta.cpp)
target_link_libraries(test_nvinfer_preprocess_meta PRIVATE gstelements_nvinfer
                                                           gstelements_nvdspreprocess)
target_compile_options(test_nvinfer_preprocess_meta PRIVATE -Wall -Wextra -Werror)
mainstream_frozen_header_warnings(test_nvinfer_preprocess_meta)
target_compile_definitions(
    test_nvinfer_preprocess_meta
    PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\""
            "NVINFER_MUX_PLUGIN=\"$<TARGET_FILE:gstnvmultistream>\""
            "NVINFER_TEST_PARSE_LIB=\"$<TARGET_FILE:nvinfer_test_parse_custom>\"")
add_dependencies(test_nvinfer_preprocess_meta gstnvmultistream nvinfer_test_parse_custom)
set_target_properties(test_nvinfer_preprocess_meta PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
add_test(NAME nvinfer_preprocess_meta COMMAND test_nvinfer_preprocess_meta)
set_tests_properties(nvinfer_preprocess_meta PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer test_nvinfer.c)
target_link_libraries(test_nvinfer PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer COMMAND test_nvinfer)

add_executable(test_nvinfer_overlap test_nvinfer_overlap.c)
target_link_libraries(test_nvinfer_overlap PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer_overlap PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer_overlap COMMAND test_nvinfer_overlap)
set_tests_properties(nvinfer_overlap PROPERTIES TIMEOUT 30)

add_executable(test_nvinfer_cluster test_nvinfer_cluster.c)
target_link_libraries(test_nvinfer_cluster PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer_cluster PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer_cluster COMMAND test_nvinfer_cluster)

add_executable(test_nvinfer_functional test_nvinfer_functional.c)
target_link_libraries(test_nvinfer_functional PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_functional PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_functional
                           PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_functional COMMAND test_nvinfer_functional)
set_tests_properties(nvinfer_functional PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_roi test_nvinfer_roi.c)
target_link_libraries(test_nvinfer_roi PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_roi PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_roi PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_roi_dummy COMMAND test_nvinfer_roi dummy)
set_tests_properties(nvinfer_roi_dummy PROPERTIES TIMEOUT 60)
add_test(NAME nvinfer_roi_resnet COMMAND test_nvinfer_roi resnet)
set_tests_properties(nvinfer_roi_resnet PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_roi_hip test_nvinfer_roi_hip.c)
target_link_libraries(test_nvinfer_roi_hip PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_roi_hip PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_roi_hip
                           PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_roi_hip COMMAND test_nvinfer_roi_hip)
set_tests_properties(nvinfer_roi_hip PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_preproc_hip test_nvinfer_preproc_hip.c)
target_link_libraries(test_nvinfer_preproc_hip PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_preproc_hip PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_preproc_hip
                           PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_preproc_hip COMMAND test_nvinfer_preproc_hip)
set_tests_properties(nvinfer_preproc_hip PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_device_surface test_nvinfer_device_surface.c)
target_link_libraries(test_nvinfer_device_surface PRIVATE gstelements_nvinfer gstelements_mux
                                                          nvbufsurface)
target_compile_options(test_nvinfer_device_surface PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer_device_surface COMMAND test_nvinfer_device_surface)
if(EXISTS "/dev/dri/renderD128")
    set_tests_properties(
        nvinfer_device_surface
        PROPERTIES TIMEOUT 60 ENVIRONMENT
                   "MAINSTREAM_VA_RENDER_DEVICE=128;MAINSTREAM_545_HARDWARE=1")
else()
    set_tests_properties(nvinfer_device_surface PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION
                                                           "^SKIP")
endif()

add_executable(test_nvinfer_migraphx_device test_nvinfer_migraphx_device.c)
if(TARGET gstelements_nvinfer_hip)
    target_link_options(test_nvinfer_migraphx_device PRIVATE -Wl,--wrap=hipMemcpy
                        -Wl,--wrap=hipMemcpyAsync -Wl,--wrap=hipStreamSynchronize)
    target_compile_definitions(test_nvinfer_migraphx_device PRIVATE MAINSTREAM_TEST_WRAP_HIP=1)
endif()
target_link_options(test_nvinfer_migraphx_device PRIVATE -Wl,--wrap=dlsym
                    -Wl,--wrap=mgx_graph_capture_scope -Wl,--wrap=provider_run)
target_link_libraries(test_nvinfer_migraphx_device PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_migraphx_device PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_migraphx_device
                           PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_migraphx_device COMMAND test_nvinfer_migraphx_device)
set_tests_properties(nvinfer_migraphx_device PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")
# Same binary with graph capture requested: only this registration runs the startup-capture, sealing
# and replay assertions.
add_test(NAME nvinfer_migraphx_device_graph COMMAND test_nvinfer_migraphx_device)
set_tests_properties(
    nvinfer_migraphx_device_graph PROPERTIES TIMEOUT 600 ENVIRONMENT "MAINSTREAM_MIGRAPHX_GRAPH=1"
                                             SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_int8 test_nvinfer_int8.c)
target_link_libraries(test_nvinfer_int8 PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_int8 PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_int8 PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_int8 COMMAND test_nvinfer_int8)
set_tests_properties(nvinfer_int8 PROPERTIES TIMEOUT 60)
add_test(NAME nvinfer_int8_compile COMMAND test_nvinfer_int8 --compile)
set_tests_properties(nvinfer_int8_compile PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_int8_calib test_int8_calib.c)
target_link_libraries(test_int8_calib PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_int8_calib PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_int8_calib PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_int8_calib COMMAND test_int8_calib)
set_tests_properties(nvinfer_int8_calib PROPERTIES TIMEOUT 60)
add_test(NAME nvinfer_int8_calib_amd COMMAND test_int8_calib --amd)
set_tests_properties(
    nvinfer_int8_calib_amd
    PROPERTIES TIMEOUT
               600
               RUN_SERIAL
               TRUE
               ENVIRONMENT
               "HIP_VISIBLE_DEVICES=0"
               SKIP_REGULAR_EXPRESSION
               "^SKIP")

# Fixture NvDsInferParseCustomFunc .so — frozen prototype, one known bbox.
add_library(nvinfer_test_parse_custom SHARED nvinfer_test_parse_custom.cpp)
target_include_directories(
    nvinfer_test_parse_custom PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
                                      "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(
    nvinfer_test_parse_custom PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                      -Wno-non-c-typedef-for-linkage)
set_target_properties(
    nvinfer_test_parse_custom
    PROPERTIES CXX_STANDARD 17
               POSITION_INDEPENDENT_CODE ON
               LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(
    test_nvinfer_migraphx_device
    PRIVATE "NVINFER_TEST_PARSE_LIB=\"$<TARGET_FILE:nvinfer_test_parse_custom>\"")
add_dependencies(test_nvinfer_migraphx_device nvinfer_test_parse_custom)

# Fixture bbox parser that records the output slice each call was given.
add_library(nvinfer_test_parse_slice SHARED nvinfer_test_parse_slice.cpp)
target_include_directories(
    nvinfer_test_parse_slice PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
                                     "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(
    nvinfer_test_parse_slice PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                     -Wno-non-c-typedef-for-linkage)
set_target_properties(
    nvinfer_test_parse_slice
    PROPERTIES CXX_STANDARD 17
               POSITION_INDEPENDENT_CODE ON
               LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(
    test_nvinfer_migraphx_device
    PRIVATE "NVINFER_TEST_SLICE_LIB=\"$<TARGET_FILE:nvinfer_test_parse_slice>\"")
add_dependencies(test_nvinfer_migraphx_device nvinfer_test_parse_slice)

add_executable(test_nvinfer_custom_parser test_nvinfer_custom_parser.c)
target_link_libraries(test_nvinfer_custom_parser PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_custom_parser PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinfer_custom_parser
    PRIVATE "NVINFER_TEST_PARSE_LIB=\"$<TARGET_FILE:nvinfer_test_parse_custom>\"")
add_dependencies(test_nvinfer_custom_parser nvinfer_test_parse_custom)
add_test(NAME nvinfer_custom_parser COMMAND test_nvinfer_custom_parser)
set_tests_properties(nvinfer_custom_parser PROPERTIES TIMEOUT 60)

# Contract fixture: records parser inputs, returns fixed object lists.
add_library(nvinfer_test_parse_contract SHARED nvinfer_test_parse_contract.cpp)
target_include_directories(
    nvinfer_test_parse_contract PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
                                        "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(
    nvinfer_test_parse_contract PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                        -Wno-non-c-typedef-for-linkage)
set_target_properties(
    nvinfer_test_parse_contract
    PROPERTIES CXX_STANDARD 17
               POSITION_INDEPENDENT_CODE ON
               LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_nvinfer_custom_parser_contract test_nvinfer_custom_parser_contract.c)
target_link_libraries(test_nvinfer_custom_parser_contract PRIVATE gstelements_nvinfer
                                                                  ${CMAKE_DL_LIBS} m)
target_compile_options(test_nvinfer_custom_parser_contract PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinfer_custom_parser_contract
    PRIVATE "NVINFER_TEST_CONTRACT_LIB=\"$<TARGET_FILE:nvinfer_test_parse_contract>\"")
add_dependencies(test_nvinfer_custom_parser_contract nvinfer_test_parse_contract)
add_test(NAME nvinfer_custom_parser_contract COMMAND test_nvinfer_custom_parser_contract)
set_tests_properties(nvinfer_custom_parser_contract PROPERTIES TIMEOUT 60)

add_library(nvinfer_test_parse_remainder SHARED nvinfer_test_parse_remainder.cpp)
target_include_directories(
    nvinfer_test_parse_remainder PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
                                         "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(
    nvinfer_test_parse_remainder PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                         -Wno-non-c-typedef-for-linkage)
set_target_properties(
    nvinfer_test_parse_remainder
    PROPERTIES CXX_STANDARD 17
               POSITION_INDEPENDENT_CODE ON
               LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_nvinfer_config_remainder test_nvinfer_config_remainder.c)
target_link_libraries(test_nvinfer_config_remainder PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS} m)
target_compile_options(test_nvinfer_config_remainder PRIVATE -Wall -Wextra -Werror)
if(TARGET gstelements_nvinfer_hip)
    target_compile_definitions(test_nvinfer_config_remainder PRIVATE MAINSTREAM_HAVE_HIP=1)
endif()
target_compile_definitions(
    test_nvinfer_config_remainder
    PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\""
            "NVINFER_TEST_REMAINDER_LIB=\"$<TARGET_FILE:nvinfer_test_parse_remainder>\"")
add_dependencies(test_nvinfer_config_remainder nvinfer_test_parse_remainder)
add_test(NAME nvinfer_config_remainder COMMAND test_nvinfer_config_remainder)
set_tests_properties(nvinfer_config_remainder PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77)

# Fixture NvDsInferPluginFactoryRuntimeGet .so — HIP vtable, not TensorRT.
add_library(nvinfer_test_plugin SHARED nvinfer_test_plugin.cpp)
target_include_directories(
    nvinfer_test_plugin PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
                                "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(
    nvinfer_test_plugin PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                -Wno-non-c-typedef-for-linkage)
set_target_properties(
    nvinfer_test_plugin
    PROPERTIES CXX_STANDARD 17
               POSITION_INDEPENDENT_CODE ON
               LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
if(TARGET gstelements_nvinfer_hip)
    if(NOT CMAKE_HIP_COMPILER AND EXISTS /opt/rocm/lib/llvm/bin/clang++)
        set(CMAKE_HIP_COMPILER /opt/rocm/lib/llvm/bin/clang++)
    endif()
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    enable_language(HIP)
    list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
    find_package(hip REQUIRED)
    set_source_files_properties(nvinfer_test_plugin_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(nvinfer_test_plugin_hip OBJECT nvinfer_test_plugin_hip.cu)
    target_link_libraries(nvinfer_test_plugin_hip PRIVATE hip::device)
    target_compile_options(nvinfer_test_plugin_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(
        nvinfer_test_plugin_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                                           HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(nvinfer_test_plugin PRIVATE $<TARGET_OBJECTS:nvinfer_test_plugin_hip>)
    target_compile_definitions(nvinfer_test_plugin PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(nvinfer_test_plugin PRIVATE hip::host)
    set_target_properties(
        nvinfer_test_plugin PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES
                                                           "${CMAKE_HIP_ARCHITECTURES}")
endif()

add_library(nvinfer_test_plugin_standalone SHARED nvinfer_test_plugin_standalone.c)
target_include_directories(
    nvinfer_test_plugin_standalone PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
                                           "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(nvinfer_test_plugin_standalone PRIVATE -Wall -Wextra -Werror)
set_target_properties(
    nvinfer_test_plugin_standalone
    PROPERTIES POSITION_INDEPENDENT_CODE ON LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_nvinfer_plugin test_nvinfer_plugin.c)
target_link_libraries(test_nvinfer_plugin PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_plugin PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinfer_plugin
    PRIVATE "NVINFER_TEST_PLUGIN_LIB=\"$<TARGET_FILE:nvinfer_test_plugin>\""
            "NVINFER_TEST_STANDALONE_LIB=\"$<TARGET_FILE:nvinfer_test_plugin_standalone>\""
            "NVINFER_TEST_PARSE_LIB=\"$<TARGET_FILE:nvinfer_test_parse_custom>\""
            "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_dependencies(test_nvinfer_plugin nvinfer_test_plugin nvinfer_test_plugin_standalone
                 nvinfer_test_parse_custom)
add_test(NAME nvinfer_plugin COMMAND test_nvinfer_plugin)
set_tests_properties(nvinfer_plugin PROPERTIES TIMEOUT 60)

add_executable(test_nvinfer_plugin_hip test_nvinfer_plugin_hip.c)
target_link_libraries(test_nvinfer_plugin_hip PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_plugin_hip PRIVATE -Wall -Wextra -Werror)
if(TARGET gstelements_nvinfer_hip)
    target_compile_definitions(test_nvinfer_plugin_hip PRIVATE MAINSTREAM_HAVE_HIP=1)
endif()
target_compile_definitions(
    test_nvinfer_plugin_hip PRIVATE "NVINFER_TEST_PLUGIN_LIB=\"$<TARGET_FILE:nvinfer_test_plugin>\""
                                    "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_dependencies(test_nvinfer_plugin_hip nvinfer_test_plugin)
add_test(NAME nvinfer_plugin_hip COMMAND test_nvinfer_plugin_hip)
set_tests_properties(nvinfer_plugin_hip PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP")

set_target_properties(
    test_nvinfer
    test_nvinfer_cluster
    test_nvinfer_functional
    test_nvinfer_roi
    test_nvinfer_roi_hip
    test_nvinfer_preproc_hip
    test_nvinfer_device_surface
    test_nvinfer_migraphx_device
    test_nvinfer_int8
    test_int8_calib
    test_nvinfer_custom_parser
    test_nvinfer_custom_parser_contract
    test_nvinfer_config_remainder
    test_nvinfer_plugin
    test_nvinfer_plugin_hip
    PROPERTIES LINKER_LANGUAGE CXX)

if(TARGET gstelements_nvinfer_hip OR TARGET nvds_roi_gather_hip)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        gstelements_nvinfer
        gstnvinfer
        test_nvinfer
        test_nvinfer_cluster
        test_nvinfer_functional
        test_nvinfer_roi
        test_nvinfer_roi_hip
        test_nvinfer_preproc_hip
        test_nvinfer_device_surface
        test_nvinfer_migraphx_device
        test_nvinfer_int8
        test_int8_calib
        test_nvinfer_custom_parser
        test_nvinfer_custom_parser_contract
        test_nvinfer_config_remainder
        test_nvinfer_plugin
        test_nvinfer_plugin_hip
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()

# Primary output staging: public numerical/parser contract plus owned HIP resource observers.
add_executable(test_nvinfer_primary_staging test_nvinfer_primary_staging.c)
target_link_libraries(test_nvinfer_primary_staging PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_primary_staging PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinfer_primary_staging
    PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\""
            "NVINFER_TEST_PARSE_LIB=\"$<TARGET_FILE:nvinfer_test_parse_custom>\"")
add_dependencies(test_nvinfer_primary_staging nvinfer_test_parse_custom)
set_target_properties(test_nvinfer_primary_staging PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_nvinfer_hip)
    target_compile_definitions(test_nvinfer_primary_staging PRIVATE MAINSTREAM_TEST_WRAP_HIP=1)
    target_link_options(
        test_nvinfer_primary_staging
        PRIVATE
        -Wl,--wrap=hipHostMalloc
        -Wl,--wrap=hipHostFree
        -Wl,--wrap=hipMemcpy
        -Wl,--wrap=hipMemcpyAsync
        -Wl,--wrap=hipStreamCreateWithFlags
        -Wl,--wrap=hipStreamDestroy
        -Wl,--wrap=hipStreamSynchronize)
endif()
add_test(NAME nvinfer_primary_staging COMMAND test_nvinfer_primary_staging)
set_tests_properties(nvinfer_primary_staging PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP")

# YOLO GPU decode: opt-in capability and equivalence to the open, unchanged CPU decoder.
set(YOLO_REFERENCE_DIR
    "${NVINFER_REPO_ROOT}/tools/yolo_deepstream/deepstream_yolo/nvdsinfer_custom_impl_Yolo")
add_library(nvinfer_yolo_reference SHARED "${YOLO_REFERENCE_DIR}/nvdsparsebbox_Yolo.cpp")
target_include_directories(
    nvinfer_yolo_reference PRIVATE "${NVINFER_REPO_ROOT}/includes"
                                   "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer")
target_compile_options(
    nvinfer_yolo_reference PRIVATE -Wno-deprecated-declarations -Wno-non-c-typedef-for-linkage
                                   -Wno-missing-field-initializers)
foreach(kind reference layout gpu)
    if(kind STREQUAL "layout")
        add_executable(test_nvinfer_yolo_${kind} test_nvinfer_yolo_${kind}.c)
    else()
        add_executable(test_nvinfer_yolo_${kind} test_nvinfer_yolo_${kind}.cpp)
    endif()
    target_include_directories(test_nvinfer_yolo_${kind} PRIVATE "${YOLO_REFERENCE_DIR}")
    target_link_libraries(test_nvinfer_yolo_${kind} PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
    add_dependencies(test_nvinfer_yolo_${kind} nvinfer_yolo_reference)
    target_compile_options(
        test_nvinfer_yolo_${kind}
        PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                $<$<COMPILE_LANGUAGE:CXX>:-Wno-non-c-typedef-for-linkage> -UNDEBUG)
    set_target_properties(test_nvinfer_yolo_${kind} PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
    add_test(NAME nvinfer_yolo_${kind} COMMAND test_nvinfer_yolo_${kind}
                                               $<TARGET_FILE:nvinfer_yolo_reference>)
    set_tests_properties(nvinfer_yolo_${kind} PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION
                                                         "^SKIP")
endforeach()
if(TARGET gstelements_nvinfer_hip)
    target_compile_definitions(test_nvinfer_yolo_gpu PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_options(test_nvinfer_yolo_gpu PRIVATE -Wl,--wrap=hipMalloc -Wl,--wrap=hipHostMalloc
                        -Wl,--wrap=hipMemcpyAsync -Wl,--wrap=hipStreamSynchronize)
endif()

add_executable(test_nvinfer_yolo_metadata test_nvinfer_yolo_metadata.c)
target_link_libraries(test_nvinfer_yolo_metadata PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer_yolo_metadata PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_compile_definitions(
    test_nvinfer_yolo_metadata
    PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\""
            "NVINFER_YOLO_REFERENCE_LIB=\"$<TARGET_FILE:nvinfer_yolo_reference>\"")
add_dependencies(test_nvinfer_yolo_metadata nvinfer_yolo_reference)
set_target_properties(test_nvinfer_yolo_metadata PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_nvinfer_hip)
    target_compile_definitions(test_nvinfer_yolo_metadata PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_options(
        test_nvinfer_yolo_metadata PRIVATE -Wl,--wrap=provider_run
        -Wl,--wrap=provider_outputs_release -Wl,--wrap=hipMemcpyAsync -Wl,--wrap=hipMalloc)
endif()
add_test(NAME nvinfer_yolo_metadata COMMAND test_nvinfer_yolo_metadata)
set_tests_properties(nvinfer_yolo_metadata PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP")

# Engine and parsers end to end on the CPU: stand-in MgxApi through mgx_set_api().
add_executable(test_nvinfer_mock_provider test_nvinfer_mock_provider.c nvinfer_mock_mgx.c)
target_link_libraries(test_nvinfer_mock_provider PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS} m)
target_compile_options(test_nvinfer_mock_provider PRIVATE -Wall -Wextra -Werror)
# Empty meta pools for the classifier paths (nvdsmeta.h does not promise an acquire succeeds).
target_link_options(
    test_nvinfer_mock_provider PRIVATE -Wl,--wrap=nvds_acquire_obj_meta_from_pool
    -Wl,--wrap=nvds_acquire_classifier_meta_from_pool
    -Wl,--wrap=nvds_acquire_label_info_meta_from_pool)
target_compile_definitions(
    test_nvinfer_mock_provider
    PRIVATE "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\""
            "NVINFER_TEST_CONTRACT_LIB=\"$<TARGET_FILE:nvinfer_test_parse_contract>\""
            "NVINFER_TEST_REMAINDER_LIB=\"$<TARGET_FILE:nvinfer_test_parse_remainder>\"")
add_dependencies(test_nvinfer_mock_provider nvinfer_test_parse_contract
                 nvinfer_test_parse_remainder)
set_target_properties(test_nvinfer_mock_provider PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_nvinfer_hip)
    set_target_properties(test_nvinfer_mock_provider PROPERTIES HIP_ARCHITECTURES
                                                                "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvinfer_mock_provider COMMAND test_nvinfer_mock_provider)
set_tests_properties(nvinfer_mock_provider PROPERTIES TIMEOUT 120)
add_test(NAME nvinfer_mock_provider_host COMMAND test_nvinfer_mock_provider)
set_tests_properties(
    nvinfer_mock_provider_host PROPERTIES TIMEOUT 120 ENVIRONMENT
                                          "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")

# On-the-fly model update contract (model-engine-file live swap + model-updated signal).
find_package(PkgConfig REQUIRED)
pkg_check_modules(NVINFER_OTA_APP REQUIRED IMPORTED_TARGET gstreamer-app-1.0)
add_executable(test_nvinfer_model_update test_nvinfer_model_update.c nvinfer_mock_mgx.c)
target_link_libraries(test_nvinfer_model_update PRIVATE gstelements_nvinfer
                                                        PkgConfig::NVINFER_OTA_APP)
target_compile_options(test_nvinfer_model_update PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvinfer_model_update PROPERTIES LINKER_LANGUAGE CXX)
if(TARGET gstelements_nvinfer_hip)
    set_target_properties(test_nvinfer_model_update PROPERTIES HIP_ARCHITECTURES
                                                               "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_test(NAME nvinfer_model_update COMMAND test_nvinfer_model_update)
set_tests_properties(nvinfer_model_update PROPERTIES TIMEOUT 60)

# input-tensor-from-meta through the element on the stand-in MgxApi.
add_executable(test_nvinfer_mock_preprocess test_nvinfer_mock_preprocess.cpp nvinfer_mock_mgx.c)
target_link_libraries(test_nvinfer_mock_preprocess PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer_mock_preprocess PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvinfer_mock_preprocess PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
add_test(NAME nvinfer_mock_preprocess COMMAND test_nvinfer_mock_preprocess)
set_tests_properties(nvinfer_mock_preprocess PROPERTIES TIMEOUT 120)

find_package(PkgConfig REQUIRED)
pkg_check_modules(NVINFER_FAULT_GLIB REQUIRED IMPORTED_TARGET glib-2.0)

add_library(nvinfer_test_plugin_faults SHARED nvinfer_test_plugin_faults.cpp)
target_include_directories(
    nvinfer_test_plugin_faults
    PRIVATE
        "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
        "${CMAKE_SOURCE_DIR}/../tools/yolo_deepstream/deepstream_yolo/nvdsinfer_custom_impl_Yolo")
target_include_directories(nvinfer_test_plugin_faults SYSTEM BEFORE
                           PRIVATE "${CMAKE_SOURCE_DIR}/../includes")
target_link_libraries(nvinfer_test_plugin_faults PRIVATE PkgConfig::NVINFER_FAULT_GLIB)
target_compile_options(nvinfer_test_plugin_faults PRIVATE -Wall -Wextra -Werror
                                                          -Wno-missing-field-initializers)
set_target_properties(
    nvinfer_test_plugin_faults
    PROPERTIES CXX_STANDARD 17
               POSITION_INDEPENDENT_CODE ON
               LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_library(nvinfer_test_plugin_standalone_faults SHARED nvinfer_test_plugin_standalone_faults.cpp)
target_compile_options(nvinfer_test_plugin_standalone_faults PRIVATE -Wall -Wextra -Werror)
set_target_properties(
    nvinfer_test_plugin_standalone_faults
    PROPERTIES CXX_STANDARD 17
               POSITION_INDEPENDENT_CODE ON
               LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_nvinfer_tier4c1_faults test_nvinfer_tier4c1_faults.cpp nvinfer_mock_mgx.c)
target_link_libraries(test_nvinfer_tier4c1_faults PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_include_directories(test_nvinfer_tier4c1_faults SYSTEM BEFORE
                           PRIVATE "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(test_nvinfer_tier4c1_faults PRIVATE -Wall -Wextra -Werror
                                                           -Wno-missing-field-initializers)
target_compile_definitions(
    test_nvinfer_tier4c1_faults
    PRIVATE
        "NVINFER_PLUGIN_SO=\"$<TARGET_FILE:gstnvinfer>\""
        "NVINFER_TEST_FAULT_LIB=\"$<TARGET_FILE:nvinfer_test_plugin_faults>\""
        "NVINFER_TEST_STANDALONE_FAULT_LIB=\"$<TARGET_FILE:nvinfer_test_plugin_standalone_faults>\""
)
foreach(
    sym
    malloc
    calloc
    g_try_malloc
    NvDsInferDBScanCreate
    nvinfer_preproc_hip_pointer_device
    dlopen
    dlclose
    dlsym
    nvinfer_engine_open
    nvinfer_engine_prepare_primary
    nvinfer_overlap_start
    nvinfer_overlap_drain
    nvinfer_engine_primary_batch_supported
    nvinfer_engine_primary_batch_eligible
    nvinfer_engine_process_primary_batch
    nvinfer_engine_infer_frame
    nvinfer_engine_infer_object
    nvinfer_engine_note_device_surface
    nvds_create_batch_meta
    nvds_acquire_classifier_meta_from_pool
    nvds_acquire_label_info_meta_from_pool)
    target_link_options(test_nvinfer_tier4c1_faults PRIVATE "-Wl,--wrap=${sym}")
endforeach()
if(TARGET gstelements_nvinfer_hip)
    target_compile_definitions(test_nvinfer_tier4c1_faults PRIVATE MAINSTREAM_HAVE_HIP=1)
    foreach(sym hipGetDeviceCount hipMalloc hipFree hipMemset hipMemcpy hipDeviceSynchronize)
        target_link_options(test_nvinfer_tier4c1_faults PRIVATE "-Wl,--wrap=${sym}")
    endforeach()
    set_target_properties(test_nvinfer_tier4c1_faults PROPERTIES HIP_ARCHITECTURES
                                                                 "${CMAKE_HIP_ARCHITECTURES}")
endif()
set_target_properties(test_nvinfer_tier4c1_faults PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
add_dependencies(test_nvinfer_tier4c1_faults gstnvinfer nvinfer_test_plugin_faults
                 nvinfer_test_plugin_standalone_faults)
add_test(NAME nvinfer_tier4c1_faults COMMAND test_nvinfer_tier4c1_faults)
set_tests_properties(nvinfer_tier4c1_faults PROPERTIES TIMEOUT 120)

add_executable(test_nvinfer_engine_faults test_nvinfer_engine_faults.cpp nvinfer_mock_mgx.c)
target_link_libraries(test_nvinfer_engine_faults PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_include_directories(test_nvinfer_engine_faults SYSTEM BEFORE
                           PRIVATE "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(test_nvinfer_engine_faults PRIVATE -Wall -Wextra -Werror
                                                          -Wno-missing-field-initializers)
target_compile_definitions(
    test_nvinfer_engine_faults
    PRIVATE "NVINFER_TEST_FAULT_LIB=\"$<TARGET_FILE:nvinfer_test_plugin_faults>\"")
foreach(
    sym
    g_try_malloc
    g_try_malloc0
    g_try_malloc0_n
    nvds_acquire_user_meta_from_pool
    nvds_acquire_label_info_meta_from_pool
    NvBufSurfaceCreate
    NvBufSurfaceMap
    NvBufSurfaceMapCudaBuffer
    NvBufSurfaceUnMapCudaBuffer
    nvds_roi_gather
    provider_create
    provider_run
    provider_set_int8_calibration
    provider_compile_target
    dlopen
    dlclose
    dlsym
    nvinfer_preproc_hip_available
    nvinfer_preproc_nv12_hip)
    target_link_options(test_nvinfer_engine_faults PRIVATE "-Wl,--wrap=${sym}")
endforeach()
get_target_property(NVINFER_FAULT_SURF_DEFS nvbufsurface COMPILE_DEFINITIONS)
if("MAINSTREAM_HAVE_VA=1" IN_LIST NVINFER_FAULT_SURF_DEFS)
    target_compile_definitions(test_nvinfer_engine_faults PRIVATE MAINSTREAM_HAVE_VA=1)
    target_include_directories(test_nvinfer_engine_faults
                               PRIVATE "${CMAKE_SOURCE_DIR}/libs/surface")
    target_link_options(test_nvinfer_engine_faults PRIVATE "-Wl,--wrap=nv_va_surface_hip_acquire")
endif()
if(TARGET gstelements_nvinfer_hip)
    target_compile_definitions(test_nvinfer_engine_faults PRIVATE MAINSTREAM_HAVE_HIP=1)
    foreach(
        sym
        nvinfer_preproc_nv12_hip_async
        nvinfer_preproc_hip_synchronize
        nvinfer_preproc_hip_subtract_mean
        nvinfer_yolo_gpu_prepare
        nvinfer_yolo_gpu_decode
        nvinfer_yolo_gpu_destroy
        hipMemGetInfo
        hipMalloc
        hipFree
        hipMemset
        hipMemcpy
        hipMemcpyAsync
        hipHostMalloc
        hipHostFree
        hipStreamCreateWithFlags
        hipStreamDestroy
        hipStreamSynchronize)
        target_link_options(test_nvinfer_engine_faults PRIVATE "-Wl,--wrap=${sym}")
    endforeach()
    set_target_properties(test_nvinfer_engine_faults PROPERTIES HIP_ARCHITECTURES
                                                                "${CMAKE_HIP_ARCHITECTURES}")
endif()
set_target_properties(test_nvinfer_engine_faults PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
add_dependencies(test_nvinfer_engine_faults nvinfer_test_plugin_faults)
add_test(NAME nvinfer_engine_faults COMMAND test_nvinfer_engine_faults)
set_tests_properties(nvinfer_engine_faults PROPERTIES TIMEOUT 120)
