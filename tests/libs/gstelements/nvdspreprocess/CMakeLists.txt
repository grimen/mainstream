get_filename_component(PREPROCESS_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

find_package(PkgConfig REQUIRED)
pkg_check_modules(PREPROCESS_TEST_GSTAPP REQUIRED IMPORTED_TARGET gstreamer-app-1.0)

add_executable(test_nvdspreprocess test_nvdspreprocess.cpp)
# Open custom-lib ABI variants that each fail one documented entry point.
foreach(mode 1 2 3 4)
    add_library(preprocess_fail_custom_${mode} MODULE failing_custom_lib.c)
    target_include_directories(preprocess_fail_custom_${mode}
                               PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvdspreprocess")
    target_compile_definitions(preprocess_fail_custom_${mode} PRIVATE FAIL_MODE=${mode})
    target_compile_options(preprocess_fail_custom_${mode} PRIVATE -Wall -Wextra -Werror)
    set_target_properties(preprocess_fail_custom_${mode} PROPERTIES PREFIX "")
    add_dependencies(test_nvdspreprocess preprocess_fail_custom_${mode})
endforeach()
target_link_libraries(test_nvdspreprocess PRIVATE gstelements_nvdspreprocess ${CMAKE_DL_LIBS})
# Failure injection at the library boundary: the test defines __wrap_* that pass through unless a
# test arms them.
target_link_options(
    test_nvdspreprocess
    PRIVATE
    "LINKER:--wrap=NvBufSurfaceCreate"
    "LINKER:--wrap=NvBufSurfaceMap"
    "LINKER:--wrap=nvds_roi_gather"
    "LINKER:--wrap=malloc"
    "LINKER:--wrap=calloc")
target_compile_options(test_nvdspreprocess PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvdspreprocess
    PRIVATE "PREPROCESS_FIXTURE_DIR=\"${PREPROCESS_FIXTURE_DIR}\""
            "MUX_PLUGIN_PATH=\"$<TARGET_FILE:gstnvmultistream>\""
            "PREPROCESS_PLUGIN_PATH=\"$<TARGET_FILE:gstnvdspreprocess>\""
            "CUSTOM2D_LIB=\"$<TARGET_FILE:custom2d_preprocess>\""
            "FAIL_LIB_1=\"$<TARGET_FILE:preprocess_fail_custom_1>\""
            "FAIL_LIB_2=\"$<TARGET_FILE:preprocess_fail_custom_2>\""
            "FAIL_LIB_3=\"$<TARGET_FILE:preprocess_fail_custom_3>\""
            "FAIL_LIB_4=\"$<TARGET_FILE:preprocess_fail_custom_4>\"")
add_dependencies(test_nvdspreprocess gstnvmultistream custom2d_preprocess gstnvdspreprocess)
set_target_properties(test_nvdspreprocess PROPERTIES LINKER_LANGUAGE CXX CXX_STANDARD 17)

add_test(NAME nvdspreprocess COMMAND test_nvdspreprocess)
set_tests_properties(nvdspreprocess PROPERTIES TIMEOUT 60)

add_test(NAME nvdspreprocess_host COMMAND test_nvdspreprocess)
set_tests_properties(nvdspreprocess_host PROPERTIES TIMEOUT 60 ENVIRONMENT
                                                    "HIP_VISIBLE_DEVICES=;ROCR_VISIBLE_DEVICES=")

add_test(NAME nvdspreprocess_plugin COMMAND test_nvdspreprocess plugin)
set_tests_properties(nvdspreprocess_plugin PROPERTIES TIMEOUT 60)

add_test(NAME nvdspreprocess_plugin_register COMMAND test_nvdspreprocess plugin-register)
set_tests_properties(nvdspreprocess_plugin_register PROPERTIES TIMEOUT 60)

add_test(NAME nvdspreprocess_gpu COMMAND test_nvdspreprocess gpu)
set_tests_properties(nvdspreprocess_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

if(NOT CMAKE_HIP_ARCHITECTURES)
    set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
endif()
if(TARGET gstelements_nvdspreprocess_hip)
    set_target_properties(
        test_nvdspreprocess PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES
                                                           "${CMAKE_HIP_ARCHITECTURES}")

    # Sequence path on a real device, through a stand-in CustomSequenceTensorPreparation library at
    # the library boundary.
    add_library(preprocess_sequence_standin MODULE sequence_standin_lib.cpp)
    target_include_directories(
        preprocess_sequence_standin BEFORE
        PRIVATE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvdspreprocess/cuda_shim"
                "${CMAKE_SOURCE_DIR}/gst-plugins/gst-nvdspreprocess/include"
                "${CMAKE_CURRENT_SOURCE_DIR}" /opt/rocm/include)
    target_compile_definitions(preprocess_sequence_standin PRIVATE __HIP_PLATFORM_AMD__)
    target_compile_options(preprocess_sequence_standin PRIVATE -Wall -Wextra -Werror
                                                               -Wno-non-c-typedef-for-linkage)
    target_link_libraries(
        preprocess_sequence_standin PRIVATE nvds_meta PkgConfig::PREPROCESS_TEST_GSTAPP
                                            /opt/rocm/lib/libamdhip64.so)
    set_target_properties(preprocess_sequence_standin PROPERTIES PREFIX "" CXX_STANDARD 17)

    add_executable(test_nvdspreprocess_sequence_gpu test_nvdspreprocess_sequence_gpu.cpp)
    target_link_libraries(
        test_nvdspreprocess_sequence_gpu PRIVATE gstelements_nvdspreprocess
                                                 PkgConfig::PREPROCESS_TEST_GSTAPP ${CMAKE_DL_LIBS})
    target_compile_options(test_nvdspreprocess_sequence_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(
        test_nvdspreprocess_sequence_gpu
        PRIVATE "STANDIN_LIB=\"$<TARGET_FILE:preprocess_sequence_standin>\""
                "MUX_PLUGIN_PATH=\"$<TARGET_FILE:gstnvmultistream>\"")
    add_dependencies(test_nvdspreprocess_sequence_gpu preprocess_sequence_standin gstnvmultistream)
    set_target_properties(
        test_nvdspreprocess_sequence_gpu
        PROPERTIES LINKER_LANGUAGE CXX
                   CXX_STANDARD 17
                   HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    add_test(NAME nvdspreprocess_sequence_gpu COMMAND test_nvdspreprocess_sequence_gpu)
    set_tests_properties(nvdspreprocess_sequence_gpu PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION
                                                                "^SKIP")
endif()

add_executable(test_nvdspreprocess_faults test_nvdspreprocess_faults.cpp)
target_link_libraries(
    test_nvdspreprocess_faults PRIVATE gstelements_nvdspreprocess PkgConfig::PREPROCESS_TEST_GSTAPP
                                       ${CMAKE_DL_LIBS})
target_include_directories(
    test_nvdspreprocess_faults PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/nvdspreprocess
                                       ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_nvdspreprocess_faults PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvdspreprocess_faults PRIVATE "CUSTOM2D_LIB=\"$<TARGET_FILE:custom2d_preprocess>\""
                                       "FAIL_LIB_1=\"$<TARGET_FILE:preprocess_fail_custom_1>\"")
if(TARGET preprocess_sequence_standin)
    target_compile_definitions(test_nvdspreprocess_faults
                               PRIVATE "STANDIN_LIB=\"$<TARGET_FILE:preprocess_sequence_standin>\"")
    add_dependencies(test_nvdspreprocess_faults preprocess_sequence_standin)
endif()
target_link_options(
    test_nvdspreprocess_faults
    PRIVATE
    -Wl,--wrap=nvdspreprocess_hip_available
    -Wl,--wrap=nvdspreprocess_hip_select_device
    -Wl,--wrap=nvdspreprocess_hip_alloc
    -Wl,--wrap=nvdspreprocess_hip_copy_device
    -Wl,--wrap=nvdspreprocess_hip_copy_to_host
    -Wl,--wrap=nvdspreprocess_hip_copy_to_device
    -Wl,--wrap=nvdspreprocess_hip_roi_to_tensor
    -Wl,--wrap=NvBufSurfaceCreate
    -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=nvds_roi_gather
    -Wl,--wrap=nvds_acquire_user_meta_from_pool
    -Wl,--wrap=nvds_acquire_frame_meta_from_pool
    -Wl,--wrap=malloc)
set_target_properties(test_nvdspreprocess_faults PROPERTIES LINKER_LANGUAGE CXX CXX_STANDARD 17)
if(TARGET gstelements_nvdspreprocess_hip)
    set_target_properties(test_nvdspreprocess_faults PROPERTIES HIP_ARCHITECTURES
                                                                "${CMAKE_HIP_ARCHITECTURES}")
endif()
add_dependencies(test_nvdspreprocess_faults custom2d_preprocess preprocess_fail_custom_1)
add_test(NAME nvdspreprocess_faults COMMAND test_nvdspreprocess_faults)
set_tests_properties(nvdspreprocess_faults PROPERTIES TIMEOUT 60 ENVIRONMENT
                                                      "HIP_VISIBLE_DEVICES=0")
