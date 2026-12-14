get_filename_component(NVINFERSERVER_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

add_executable(test_nvinferserver test_nvinferserver.c)
target_link_libraries(test_nvinferserver PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvinferserver PRIVATE -Wl,--wrap=nvds_acquire_frame_meta_from_pool
                    -Wl,--wrap=nvds_acquire_obj_meta_from_pool)
add_test(NAME nvinferserver COMMAND test_nvinferserver)
set_tests_properties(nvinferserver PROPERTIES TIMEOUT 60)

add_executable(test_nvinferserver_live test_nvinferserver_live.c)
target_link_libraries(test_nvinferserver_live PRIVATE gstelements_nvinferserver ${CMAKE_DL_LIBS})
target_compile_options(test_nvinferserver_live PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferserver_live
                           PRIVATE "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\"")
add_test(NAME nvinferserver_live COMMAND test_nvinferserver_live)
set_tests_properties(nvinferserver_live PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinferserver_triton test_nvinferserver_triton.c)
target_link_libraries(test_nvinferserver_triton PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver_triton PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinferserver_triton COMMAND test_nvinferserver_triton)
set_tests_properties(nvinferserver_triton PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")

add_library(nvinferserver_fake_ort_ep SHARED fake_ort_ep.c)
target_include_directories(nvinferserver_fake_ort_ep
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinferserver)
target_compile_options(nvinferserver_fake_ort_ep PRIVATE -Wall -Wextra -Werror)
set_target_properties(
    nvinferserver_fake_ort_ep PROPERTIES OUTPUT_NAME fake_ort_ep LIBRARY_OUTPUT_DIRECTORY
                                                                 ${CMAKE_BINARY_DIR}/tests)

# The same stand-in with the pre-V2 MIGraphX export, and under the runtime's soname.
add_library(nvinferserver_fake_ort_legacy SHARED fake_ort_ep.c)
target_include_directories(nvinferserver_fake_ort_legacy
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinferserver)
target_compile_definitions(nvinferserver_fake_ort_legacy PRIVATE FAKE_ORT_LEGACY)
target_compile_options(nvinferserver_fake_ort_legacy PRIVATE -Wall -Wextra -Werror)
set_target_properties(
    nvinferserver_fake_ort_legacy PROPERTIES OUTPUT_NAME fake_ort_legacy LIBRARY_OUTPUT_DIRECTORY
                                                                         ${CMAKE_BINARY_DIR}/tests)
set(NVINFERSERVER_ORT_SONAME_DIR "${CMAKE_BINARY_DIR}/tests/ort-soname")
add_custom_command(
    TARGET nvinferserver_fake_ort_ep
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${NVINFERSERVER_ORT_SONAME_DIR}"
    COMMAND ${CMAKE_COMMAND} -E create_symlink "$<TARGET_FILE:nvinferserver_fake_ort_ep>"
            "${NVINFERSERVER_ORT_SONAME_DIR}/libonnxruntime.so.1")

add_executable(test_nvinferserver_ort_load test_nvinferserver_ort_load.c)
target_link_libraries(test_nvinferserver_ort_load PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver_ort_load PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvinferserver_ort_load nvinferserver_fake_ort_ep
                 nvinferserver_fake_ort_legacy nvinferserver_test_yolo_processor)
add_test(NAME nvinferserver_ort_load_soname COMMAND test_nvinferserver_ort_load soname)
set_tests_properties(nvinferserver_ort_load_soname
                     PROPERTIES ENVIRONMENT "LD_LIBRARY_PATH=${NVINFERSERVER_ORT_SONAME_DIR}")
add_test(NAME nvinferserver_ort_load_notort
         COMMAND test_nvinferserver_ort_load notort
                 $<TARGET_FILE:nvinferserver_test_yolo_processor>)
add_test(NAME nvinferserver_ort_load_legacy COMMAND test_nvinferserver_ort_load legacy
                                                    $<TARGET_FILE:nvinferserver_fake_ort_legacy>)

add_executable(test_nvinferserver_ort_ep test_nvinferserver_ort_ep.c)
target_link_libraries(test_nvinferserver_ort_ep PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver_ort_ep PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinferserver_ort_ep
    PRIVATE "NVINFERSERVER_FAKE_ORT=\"$<TARGET_FILE:nvinferserver_fake_ort_ep>\"")
add_dependencies(test_nvinferserver_ort_ep nvinferserver_fake_ort_ep)
add_test(NAME nvinferserver_ort_ep COMMAND test_nvinferserver_ort_ep)
set_tests_properties(nvinferserver_ort_ep PROPERTIES TIMEOUT 60)

set(MS_ORT_LIB_DEFAULT "")
if(DEFINED ENV{MAINSTREAM_ORT_LIB} AND NOT "$ENV{MAINSTREAM_ORT_LIB}" STREQUAL "")
    set(MS_ORT_LIB_DEFAULT "$ENV{MAINSTREAM_ORT_LIB}")
elseif(EXISTS
       "/tmp/ort-migraphx/lib/python3.12/site-packages/onnxruntime/capi/libonnxruntime.so.1.23.2")
    set(MS_ORT_LIB_DEFAULT
        "/tmp/ort-migraphx/lib/python3.12/site-packages/onnxruntime/capi/libonnxruntime.so.1.23.2")
endif()

add_executable(test_nvinferserver_ort_ep_amd test_nvinferserver_ort_ep_amd.c)
target_link_libraries(test_nvinferserver_ort_ep_amd PRIVATE gstelements_nvinferserver m)
target_compile_options(test_nvinferserver_ort_ep_amd PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinferserver_ort_ep_amd PRIVATE "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\""
                                          "MAINSTREAM_ORT_LIB_DEFAULT=\"${MS_ORT_LIB_DEFAULT}\"")
add_test(NAME nvinferserver_ort_ep_amd COMMAND test_nvinferserver_ort_ep_amd)
set(_ort_ep_env "HIP_VISIBLE_DEVICES=0")
if(NOT MS_ORT_LIB_DEFAULT STREQUAL "")
    list(APPEND _ort_ep_env "MAINSTREAM_ORT_LIB=${MS_ORT_LIB_DEFAULT}")
endif()
set_tests_properties(nvinferserver_ort_ep_amd PROPERTIES TIMEOUT 600 SKIP_REGULAR_EXPRESSION
                                                         "^SKIP" ENVIRONMENT "${_ort_ep_env}")

# The unmodified Triton sample processors and the recommended.cc count backend, built from the same
# open sources as tests/apps.
find_package(PkgConfig REQUIRED)
pkg_check_modules(NVINFERSERVER_TEST_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 glib-2.0)
set(NVINFERSERVER_SAMPLES "${NVINFERSERVER_REPO_ROOT}/src/apps/sample_apps")
add_library(
    nvinferserver_test_yolo_processor SHARED
    "${NVINFERSERVER_SAMPLES}/TritonOnnxYolo/nvdsinferserver_custom_impl_yolo/nvdsinferserver_custom_process_yolo.cpp"
)
add_library(
    nvinferserver_test_ensemble_processor SHARED
    "${NVINFERSERVER_SAMPLES}/TritonBackendEnsemble/nvdsinferserver_custom_impl_ensemble/nvdsinferserver_custom_process_ensemble.cpp"
)
foreach(target nvinferserver_test_yolo_processor nvinferserver_test_ensemble_processor)
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_include_directories(
        ${target} PRIVATE "${NVINFERSERVER_REPO_ROOT}/includes"
                          "${NVINFERSERVER_REPO_ROOT}/includes/nvdsinferserver")
    target_link_libraries(${target} PRIVATE nvds_meta PkgConfig::NVINFERSERVER_TEST_GST)
    target_compile_options(${target} PRIVATE -w)
endforeach()
set(NVINFERSERVER_TRITON_SHIM "${NVINFERSERVER_REPO_ROOT}/tests/apps/triton_ensemble/triton_shim")
add_library(
    nvinferserver_test_ensemble_backend SHARED
    "${NVINFERSERVER_SAMPLES}/TritonBackendEnsemble/nvds_triton_cpp_custom_backend/src/recommended.cc"
    "${NVINFERSERVER_TRITON_SHIM}/shim_runtime.cc")
target_compile_features(nvinferserver_test_ensemble_backend PRIVATE cxx_std_17)
target_include_directories(nvinferserver_test_ensemble_backend BEFORE
                           PRIVATE "${NVINFERSERVER_TRITON_SHIM}")
target_compile_options(nvinferserver_test_ensemble_backend PRIVATE -w)

add_executable(test_nvinferserver_triton_samples test_nvinferserver_triton_samples.c mock_mgx.c)
target_link_libraries(test_nvinferserver_triton_samples PRIVATE gstelements_nvinferserver m
                                                                ${CMAKE_DL_LIBS})
target_compile_options(test_nvinferserver_triton_samples PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinferserver_triton_samples
    PRIVATE
        "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\""
        "NVINFERSERVER_YOLO_PROCESSOR=\"$<TARGET_FILE:nvinferserver_test_yolo_processor>\""
        "NVINFERSERVER_ENSEMBLE_PROCESSOR=\"$<TARGET_FILE:nvinferserver_test_ensemble_processor>\""
        "NVINFERSERVER_ENSEMBLE_BACKEND=\"$<TARGET_FILE:nvinferserver_test_ensemble_backend>\"")
add_dependencies(test_nvinferserver_triton_samples nvinferserver_test_yolo_processor
                 nvinferserver_test_ensemble_processor nvinferserver_test_ensemble_backend)
target_link_options(test_nvinferserver_triton_samples PRIVATE
                    -Wl,--wrap=nvds_acquire_obj_meta_from_pool)
add_test(NAME nvinferserver_triton_samples COMMAND test_nvinferserver_triton_samples)
set_tests_properties(nvinferserver_triton_samples PROPERTIES TIMEOUT 120)

add_executable(test_nvinferserver_engine test_nvinferserver_engine.c mock_mgx.c)
target_link_libraries(test_nvinferserver_engine PRIVATE gstelements_nvinferserver m)
target_compile_options(test_nvinferserver_engine PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferserver_engine
                           PRIVATE "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\"")
target_link_options(
    test_nvinferserver_engine
    PRIVATE
    -Wl,--wrap=nvds_acquire_obj_meta_from_pool
    -Wl,--wrap=nvds_acquire_classifier_meta_from_pool
    -Wl,--wrap=nvds_acquire_label_info_meta_from_pool
    -Wl,--wrap=nvds_acquire_user_meta_from_pool
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym)
add_test(NAME nvinferserver_engine COMMAND test_nvinferserver_engine)
set_tests_properties(nvinferserver_engine PROPERTIES TIMEOUT 120)
add_test(NAME nvinferserver_engine_nohip COMMAND test_nvinferserver_engine nohip)
set_tests_properties(nvinferserver_engine_nohip PROPERTIES TIMEOUT 60)
add_test(NAME nvinferserver_engine_d2h COMMAND test_nvinferserver_engine d2h)
set_tests_properties(nvinferserver_engine_d2h PROPERTIES TIMEOUT 60)

find_package(Threads REQUIRED)
add_executable(test_nvinferserver_triton_http test_nvinferserver_triton_http.c)
target_link_libraries(test_nvinferserver_triton_http PRIVATE gstelements_nvinferserver
                                                             Threads::Threads)
target_compile_options(test_nvinferserver_triton_http PRIVATE -Wall -Wextra -Werror)
get_target_property(_nvis_defs gstelements_nvinferserver INTERFACE_COMPILE_DEFINITIONS)
if(_nvis_defs MATCHES "MAINSTREAM_HAVE_CURL")
    target_link_options(test_nvinferserver_triton_http PRIVATE -Wl,--wrap=curl_easy_init)
endif()
add_test(NAME nvinferserver_triton_http COMMAND test_nvinferserver_triton_http)
set_tests_properties(nvinferserver_triton_http PROPERTIES TIMEOUT 60)

add_executable(test_nvinferserver_ensemble_join test_nvinferserver_ensemble_join.cpp)
target_link_libraries(test_nvinferserver_ensemble_join PRIVATE gstelements_nvinferserver)
target_compile_features(test_nvinferserver_ensemble_join PRIVATE cxx_std_17)
target_compile_options(test_nvinferserver_ensemble_join PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinferserver_ensemble_join COMMAND test_nvinferserver_ensemble_join)
set_tests_properties(nvinferserver_ensemble_join PROPERTIES TIMEOUT 30)

add_executable(test_nvinferserver_plugin test_nvinferserver_plugin.c)
target_link_libraries(test_nvinferserver_plugin PRIVATE PkgConfig::NVINFERSERVER_TEST_GST
                                                        ${CMAKE_DL_LIBS})
target_compile_options(test_nvinferserver_plugin PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferserver_plugin
                           PRIVATE "NVINFERSERVER_PLUGIN=\"$<TARGET_FILE:gstnvinferserver>\"")
add_dependencies(test_nvinferserver_plugin gstnvinferserver)
add_test(NAME nvinferserver_plugin COMMAND test_nvinferserver_plugin)
set_tests_properties(nvinferserver_plugin PROPERTIES TIMEOUT 30)
add_test(NAME nvinferserver_plugin_static COMMAND test_nvinferserver_plugin static)
set_tests_properties(nvinferserver_plugin_static
                     PROPERTIES TIMEOUT 30 ENVIRONMENT "GST_PLUGIN_PATH=;GST_PLUGIN_SYSTEM_PATH=")

# The custom-processor and TRITONBACKEND boundaries of the YOLO and ensemble schedulers, driven by a
# test-only processor and backend.
add_library(nvinferserver_test_probe_processor SHARED probe_processor.cpp)
target_compile_features(nvinferserver_test_probe_processor PRIVATE cxx_std_17)
target_include_directories(
    nvinferserver_test_probe_processor
    PRIVATE "${NVINFERSERVER_REPO_ROOT}/includes"
            "${NVINFERSERVER_REPO_ROOT}/includes/nvdsinferserver")
target_compile_options(nvinferserver_test_probe_processor PRIVATE -Wall -Wextra -Werror
                                                                  -Wno-missing-field-initializers)
mainstream_frozen_header_warnings(nvinferserver_test_probe_processor)
add_library(nvinferserver_test_standin_backend SHARED standin_triton_backend.cc)
target_compile_features(nvinferserver_test_standin_backend PRIVATE cxx_std_17)
target_include_directories(nvinferserver_test_standin_backend BEFORE
                           PRIVATE "${NVINFERSERVER_TRITON_SHIM}")
target_compile_options(nvinferserver_test_standin_backend PRIVATE -Wall -Wextra -Werror)

add_executable(test_nvinferserver_processor_probe test_nvinferserver_processor_probe.c mock_mgx.c
                                                  alloc_fault.cpp join_fault.cpp)
target_link_libraries(test_nvinferserver_processor_probe PRIVATE gstelements_nvinferserver m
                                                                 ${CMAKE_DL_LIBS})
target_link_options(
    test_nvinferserver_processor_probe
    PRIVATE
    "-Wl,--wrap=dlopen"
    "-Wl,--wrap=dlclose"
    "-Wl,--wrap=dlsym"
    "-Wl,--wrap=provider_create"
    "-Wl,--wrap=provider_destroy"
    "-Wl,--wrap=_Z13ensemble_joinmmPKmmPKimP18EnsembleJoinRecordmPm")
target_compile_options(test_nvinferserver_processor_probe PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvinferserver_processor_probe
    PRIVATE "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\""
            "NVINFERSERVER_PROBE_PROCESSOR=\"$<TARGET_FILE:nvinferserver_test_probe_processor>\""
            "NVINFERSERVER_STANDIN_BACKEND=\"$<TARGET_FILE:nvinferserver_test_standin_backend>\"")
add_dependencies(test_nvinferserver_processor_probe nvinferserver_test_probe_processor
                 nvinferserver_test_standin_backend)
add_test(NAME nvinferserver_processor_probe COMMAND test_nvinferserver_processor_probe)
add_test(NAME nvinferserver_processor_probe_renamed COMMAND test_nvinferserver_processor_probe
                                                            renamed)
add_test(NAME nvinferserver_processor_probe_d2h COMMAND test_nvinferserver_processor_probe d2h)
set_tests_properties(nvinferserver_processor_probe nvinferserver_processor_probe_renamed
                     nvinferserver_processor_probe_d2h PROPERTIES TIMEOUT 120)
