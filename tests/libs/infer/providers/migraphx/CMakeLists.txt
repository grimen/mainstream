get_filename_component(A4_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_provider test_provider.c)
target_link_libraries(test_provider PRIVATE provider_migraphx)
target_link_options(test_provider PRIVATE -Wl,--wrap=fopen)
target_compile_options(test_provider PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_provider PRIVATE "A4_MGX_HEADER=\"${A4_REPO_ROOT}/docs/research/inference/migraphx.h\""
                          "A4_REPO_ROOT=\"${A4_REPO_ROOT}\"")
add_test(NAME provider_migraphx COMMAND test_provider)

# Observe only HIP allocation calls resolved by the provider's loader. Internal MIGraphX allocator
# behavior is outside the application-managed allocation gate.
add_executable(test_provider_buffers test_buffers.c)
target_link_libraries(test_provider_buffers PRIVATE provider_migraphx ${CMAKE_DL_LIBS} m)
target_link_options(test_provider_buffers PRIVATE -Wl,--wrap=dlsym)
target_compile_options(test_provider_buffers PRIVATE -Wall -Wextra -Werror)
add_test(NAME provider_migraphx_buffers COMMAND test_provider_buffers)
set_tests_properties(provider_migraphx_buffers PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE
                                                          SKIP_REGULAR_EXPRESSION "^SKIP")
add_test(NAME provider_migraphx_graph COMMAND test_provider_buffers)
set_tests_properties(
    provider_migraphx_graph
    PROPERTIES TIMEOUT
               600
               RUN_SERIAL
               TRUE
               ENVIRONMENT
               "MAINSTREAM_MIGRAPHX_GRAPH=1"
               SKIP_REGULAR_EXPRESSION
               "^SKIP")
add_test(NAME provider_migraphx_graph_unavailable COMMAND test_provider_buffers)
set_tests_properties(
    provider_migraphx_graph_unavailable
    PROPERTIES TIMEOUT
               600
               RUN_SERIAL
               TRUE
               ENVIRONMENT
               "MAINSTREAM_MIGRAPHX_GRAPH=1;MAINSTREAM_TEST_HIDE_GRAPH=1"
               SKIP_REGULAR_EXPRESSION
               "^SKIP")
add_subdirectory(functional)

# Provider contract cases beyond the A4 conformance test (mock MgxApi, HIP hidden).
add_executable(test_provider_contract test_provider_contract.c)
target_link_libraries(test_provider_contract PRIVATE provider_migraphx)
target_link_options(test_provider_contract PRIVATE -Wl,--wrap=dlopen)
target_compile_options(test_provider_contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME provider_migraphx_contract COMMAND test_provider_contract)

add_executable(test_int8_calib_corpus test_int8_calib_corpus.c)
target_link_libraries(test_int8_calib_corpus PRIVATE provider_migraphx)
target_link_options(
    test_int8_calib_corpus
    PRIVATE
    -Wl,--wrap=fseek
    -Wl,--wrap=fread
    -Wl,--wrap=malloc
    -Wl,--wrap=calloc
    -Wl,--wrap=free)
target_compile_options(test_int8_calib_corpus PRIVATE -Wall -Wextra -Werror)
add_test(NAME provider_migraphx_int8_calib_corpus COMMAND test_int8_calib_corpus)

# Production MIGraphX binding against CPU stand-ins for libmigraphx_c (MIGRAPHX_LIB).
foreach(variant full minimal noint8 nosave)
    add_library(fake_mgx_${variant} SHARED fake_migraphx_c.c)
    target_compile_options(fake_mgx_${variant} PRIVATE -Wall -Wextra -Werror)
endforeach()
target_compile_definitions(fake_mgx_minimal PRIVATE FAKE_MGX_MINIMAL)
target_compile_definitions(fake_mgx_noint8 PRIVATE FAKE_MGX_NO_INT8)
target_compile_definitions(fake_mgx_nosave PRIVATE FAKE_MGX_NO_SAVE)
add_executable(test_provider_raw test_provider_raw.c)
target_link_libraries(test_provider_raw PRIVATE provider_migraphx ${CMAKE_DL_LIBS})
target_link_options(
    test_provider_raw
    PRIVATE
    -Wl,--wrap=dlopen
    -Wl,--wrap=dlsym
    -Wl,--wrap=malloc
    -Wl,--wrap=calloc
    -Wl,--wrap=free
    -Wl,--wrap=pthread_setspecific
    -Wl,--wrap=pthread_mutex_init)
target_compile_options(test_provider_raw PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_provider_raw PRIVATE "A4_REPO_ROOT=\"${A4_REPO_ROOT}\"")
foreach(variant full minimal noint8 nosave)
    add_dependencies(test_provider_raw fake_mgx_${variant})
    add_test(NAME provider_migraphx_raw_${variant} COMMAND test_provider_raw ${variant})
    set_tests_properties(provider_migraphx_raw_${variant}
                         PROPERTIES ENVIRONMENT "MIGRAPHX_LIB=$<TARGET_FILE:fake_mgx_${variant}>")
endforeach()
add_test(NAME provider_migraphx_raw_absent COMMAND test_provider_raw absent)
add_test(NAME provider_migraphx_raw_hip_stub COMMAND test_provider_raw hip_stub)
set_tests_properties(provider_migraphx_raw_hip_stub
                     PROPERTIES ENVIRONMENT "MIGRAPHX_LIB=$<TARGET_FILE:fake_mgx_full>")
# ROCm's HIP runtime reporting no GPU device. HIP_VISIBLE_DEVICES=-1 hides every device, so a GPU
# host runs it too; it skips only without the HIP runtime.
foreach(variant full minimal)
    add_test(NAME provider_migraphx_raw_hip_nodevice_${variant} COMMAND test_provider_raw
                                                                        hip_nodevice)
    set_tests_properties(
        provider_migraphx_raw_hip_nodevice_${variant}
        PROPERTIES ENVIRONMENT
                   "MIGRAPHX_LIB=$<TARGET_FILE:fake_mgx_${variant}>;HIP_VISIBLE_DEVICES=-1"
                   SKIP_REGULAR_EXPRESSION "^SKIP")
endforeach()
