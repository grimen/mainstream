get_filename_component(NVINFERSERVER_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

add_executable(test_nvinferserver test_nvinferserver.c)
target_link_libraries(test_nvinferserver PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinferserver COMMAND test_nvinferserver)
set_tests_properties(nvinferserver PROPERTIES TIMEOUT 60)

add_executable(test_nvinferserver_live test_nvinferserver_live.c)
target_link_libraries(test_nvinferserver_live PRIVATE gstelements_nvinferserver ${CMAKE_DL_LIBS})
target_compile_options(test_nvinferserver_live PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferserver_live PRIVATE
    "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\"")
add_test(NAME nvinferserver_live COMMAND test_nvinferserver_live)
set_tests_properties(nvinferserver_live PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinferserver_triton test_nvinferserver_triton.c)
target_link_libraries(test_nvinferserver_triton PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver_triton PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinferserver_triton COMMAND test_nvinferserver_triton)
set_tests_properties(nvinferserver_triton PROPERTIES
    TIMEOUT 30
    SKIP_REGULAR_EXPRESSION "^SKIP")

add_library(nvinferserver_fake_ort_ep SHARED fake_ort_ep.c)
target_include_directories(nvinferserver_fake_ort_ep PRIVATE
    ${CMAKE_SOURCE_DIR}/libs/gstelements/nvinferserver)
target_compile_options(nvinferserver_fake_ort_ep PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvinferserver_fake_ort_ep PROPERTIES
    OUTPUT_NAME fake_ort_ep
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)

add_executable(test_nvinferserver_ort_ep test_nvinferserver_ort_ep.c)
target_link_libraries(test_nvinferserver_ort_ep PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver_ort_ep PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferserver_ort_ep PRIVATE
    "NVINFERSERVER_FAKE_ORT=\"$<TARGET_FILE:nvinferserver_fake_ort_ep>\"")
add_dependencies(test_nvinferserver_ort_ep nvinferserver_fake_ort_ep)
add_test(NAME nvinferserver_ort_ep COMMAND test_nvinferserver_ort_ep)
set_tests_properties(nvinferserver_ort_ep PROPERTIES TIMEOUT 60)

set(MS_ORT_LIB_DEFAULT "")
if(DEFINED ENV{MAINSTREAM_ORT_LIB} AND NOT "$ENV{MAINSTREAM_ORT_LIB}" STREQUAL "")
    set(MS_ORT_LIB_DEFAULT "$ENV{MAINSTREAM_ORT_LIB}")
elseif(EXISTS "/tmp/ort-migraphx/lib/python3.12/site-packages/onnxruntime/capi/libonnxruntime.so.1.23.2")
    set(MS_ORT_LIB_DEFAULT
        "/tmp/ort-migraphx/lib/python3.12/site-packages/onnxruntime/capi/libonnxruntime.so.1.23.2")
endif()

add_executable(test_nvinferserver_ort_ep_amd test_nvinferserver_ort_ep_amd.c)
target_link_libraries(test_nvinferserver_ort_ep_amd PRIVATE gstelements_nvinferserver m)
target_compile_options(test_nvinferserver_ort_ep_amd PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferserver_ort_ep_amd PRIVATE
    "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\""
    "MAINSTREAM_ORT_LIB_DEFAULT=\"${MS_ORT_LIB_DEFAULT}\"")
add_test(NAME nvinferserver_ort_ep_amd COMMAND test_nvinferserver_ort_ep_amd)
set(_ort_ep_env "HIP_VISIBLE_DEVICES=0")
if(NOT MS_ORT_LIB_DEFAULT STREQUAL "")
    list(APPEND _ort_ep_env "MAINSTREAM_ORT_LIB=${MS_ORT_LIB_DEFAULT}")
endif()
set_tests_properties(nvinferserver_ort_ep_amd PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP"
    ENVIRONMENT "${_ort_ep_env}")
