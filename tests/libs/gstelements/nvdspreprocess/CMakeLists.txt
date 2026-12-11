get_filename_component(PREPROCESS_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

add_executable(test_nvdspreprocess test_nvdspreprocess.cpp)
# Open custom-lib ABI variants that each fail one documented entry point.
foreach(mode 1 2 3 4)
    add_library(preprocess_fail_custom_${mode} MODULE failing_custom_lib.c)
    target_include_directories(preprocess_fail_custom_${mode} PRIVATE
                               "${CMAKE_SOURCE_DIR}/libs/gstelements/nvdspreprocess")
    target_compile_definitions(preprocess_fail_custom_${mode} PRIVATE FAIL_MODE=${mode})
    target_compile_options(preprocess_fail_custom_${mode} PRIVATE -Wall -Wextra -Werror)
    set_target_properties(preprocess_fail_custom_${mode} PROPERTIES PREFIX "")
    add_dependencies(test_nvdspreprocess preprocess_fail_custom_${mode})
endforeach()
target_link_libraries(test_nvdspreprocess PRIVATE gstelements_nvdspreprocess ${CMAKE_DL_LIBS})
# Failure injection at the library boundary: the test defines __wrap_* that
# pass through unless a test arms them.
target_link_options(test_nvdspreprocess PRIVATE
                    "LINKER:--wrap=NvBufSurfaceCreate" "LINKER:--wrap=NvBufSurfaceMap"
                    "LINKER:--wrap=nvds_roi_gather" "LINKER:--wrap=malloc"
                    "LINKER:--wrap=calloc")
target_compile_options(test_nvdspreprocess PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdspreprocess PRIVATE
                           "PREPROCESS_FIXTURE_DIR=\"${PREPROCESS_FIXTURE_DIR}\""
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
    set_target_properties(test_nvdspreprocess PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
