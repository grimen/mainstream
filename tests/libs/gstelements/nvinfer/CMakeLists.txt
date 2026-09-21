get_filename_component(NVINFER_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

add_executable(test_nvinfer test_nvinfer.c)
target_link_libraries(test_nvinfer PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer COMMAND test_nvinfer)

add_executable(test_nvinfer_cluster test_nvinfer_cluster.c)
target_link_libraries(test_nvinfer_cluster PRIVATE gstelements_nvinfer)
target_compile_options(test_nvinfer_cluster PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer_cluster COMMAND test_nvinfer_cluster)

add_executable(test_nvinfer_functional test_nvinfer_functional.c)
target_link_libraries(test_nvinfer_functional PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_functional PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_functional PRIVATE
    "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_functional COMMAND test_nvinfer_functional)
set_tests_properties(nvinfer_functional PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_roi test_nvinfer_roi.c)
target_link_libraries(test_nvinfer_roi PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_roi PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_roi PRIVATE
    "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_roi_dummy COMMAND test_nvinfer_roi dummy)
set_tests_properties(nvinfer_roi_dummy PROPERTIES TIMEOUT 60)
add_test(NAME nvinfer_roi_resnet COMMAND test_nvinfer_roi resnet)
set_tests_properties(nvinfer_roi_resnet PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_roi_hip test_nvinfer_roi_hip.c)
target_link_libraries(test_nvinfer_roi_hip PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_roi_hip PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_roi_hip PRIVATE
    "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_roi_hip COMMAND test_nvinfer_roi_hip)
set_tests_properties(nvinfer_roi_hip PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_preproc_hip test_nvinfer_preproc_hip.c)
target_link_libraries(test_nvinfer_preproc_hip PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_preproc_hip PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_preproc_hip PRIVATE
    "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_preproc_hip COMMAND test_nvinfer_preproc_hip)
set_tests_properties(nvinfer_preproc_hip PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_device_surface test_nvinfer_device_surface.c)
target_link_libraries(test_nvinfer_device_surface PRIVATE gstelements_nvinfer nvbufsurface)
target_compile_options(test_nvinfer_device_surface PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinfer_device_surface COMMAND test_nvinfer_device_surface)
set_tests_properties(nvinfer_device_surface PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinfer_migraphx_device test_nvinfer_migraphx_device.c)
target_link_libraries(test_nvinfer_migraphx_device PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_migraphx_device PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_migraphx_device PRIVATE
    "NVINFER_REPO_ROOT=\"${NVINFER_REPO_ROOT}\"")
add_test(NAME nvinfer_migraphx_device COMMAND test_nvinfer_migraphx_device)
set_tests_properties(nvinfer_migraphx_device PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

# Fixture NvDsInferParseCustomFunc .so — frozen prototype, one known bbox.
add_library(nvinfer_test_parse_custom SHARED nvinfer_test_parse_custom.cpp)
target_include_directories(nvinfer_test_parse_custom PRIVATE
                           "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer"
                           "${CMAKE_SOURCE_DIR}/../includes")
target_compile_options(nvinfer_test_parse_custom PRIVATE -Wall -Wextra -Werror
                           -Wno-missing-field-initializers -Wno-non-c-typedef-for-linkage)
set_target_properties(nvinfer_test_parse_custom PROPERTIES CXX_STANDARD 17
                      POSITION_INDEPENDENT_CODE ON
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_nvinfer_custom_parser test_nvinfer_custom_parser.c)
target_link_libraries(test_nvinfer_custom_parser PRIVATE gstelements_nvinfer ${CMAKE_DL_LIBS})
target_compile_options(test_nvinfer_custom_parser PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinfer_custom_parser PRIVATE
    "NVINFER_TEST_PARSE_LIB=\"$<TARGET_FILE:nvinfer_test_parse_custom>\"")
add_dependencies(test_nvinfer_custom_parser nvinfer_test_parse_custom)
add_test(NAME nvinfer_custom_parser COMMAND test_nvinfer_custom_parser)
set_tests_properties(nvinfer_custom_parser PROPERTIES TIMEOUT 60)

set_target_properties(test_nvinfer test_nvinfer_cluster test_nvinfer_functional test_nvinfer_roi
                      test_nvinfer_roi_hip test_nvinfer_preproc_hip test_nvinfer_device_surface
                      test_nvinfer_migraphx_device test_nvinfer_custom_parser PROPERTIES
                      LINKER_LANGUAGE CXX)

if(TARGET gstelements_nvinfer_hip OR TARGET nvds_roi_gather_hip)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(gstelements_nvinfer gstnvinfer test_nvinfer test_nvinfer_cluster
                          test_nvinfer_functional test_nvinfer_roi test_nvinfer_roi_hip
                          test_nvinfer_preproc_hip test_nvinfer_device_surface
                          test_nvinfer_migraphx_device test_nvinfer_custom_parser PROPERTIES
                          LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
