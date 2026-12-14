find_package(PkgConfig REQUIRED)
pkg_check_modules(
    GST
    REQUIRED
    IMPORTED_TARGET
    gstreamer-1.0
    gstreamer-base-1.0
    gstreamer-app-1.0
    gstreamer-video-1.0)

add_library(nvdscustom_contract MODULE customlib_contract.c)
target_include_directories(nvdscustom_contract
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/videotemplate)
target_link_libraries(nvdscustom_contract PRIVATE PkgConfig::GST)
target_compile_options(nvdscustom_contract PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdscustom_contract PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                     ${CMAKE_BINARY_DIR}/gst-plugins)

add_executable(test_nvdsvideotemplate test_nvdsvideotemplate.c)
target_link_libraries(test_nvdsvideotemplate PRIVATE gstelements_videotemplate PkgConfig::GST
                                                     ${CMAKE_DL_LIBS})
target_compile_options(test_nvdsvideotemplate PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvdsvideotemplate
    PRIVATE IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>"
            CONTRACT_LIB="$<TARGET_FILE:nvdscustom_contract>"
            CXX_LIB="$<TARGET_FILE:nvdscustom_cxx_ids>"
            FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
set_target_properties(test_nvdsvideotemplate PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_nvdsvideotemplate nvdscustom_identity nvdscustom_contract)
add_test(NAME nvdsvideotemplate COMMAND test_nvdsvideotemplate)
set_tests_properties(nvdsvideotemplate PROPERTIES TIMEOUT 60)

add_library(nvdscustom_cxx_ids MODULE customlib_cxx_ids.cpp)
target_include_directories(
    nvdscustom_cxx_ids PRIVATE ${CMAKE_SOURCE_DIR}/gst-plugins/gst-nvdsvideotemplate/includes
                               ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvdscustom_cxx_ids PRIVATE PkgConfig::GST nvdsgst_meta)
target_compile_options(nvdscustom_cxx_ids PRIVATE -Wall -Wextra -Werror -fvisibility=hidden)
set_target_properties(
    nvdscustom_cxx_ids PROPERTIES LINKER_LANGUAGE CXX LIBRARY_OUTPUT_DIRECTORY
                                                      ${CMAKE_BINARY_DIR}/gst-plugins)
add_dependencies(test_nvdsvideotemplate nvdscustom_cxx_ids)

add_library(nvdscustom_null_factory MODULE customlib_null_factory.cpp)
target_compile_options(nvdscustom_null_factory PRIVATE -Wall -Wextra -Werror -fvisibility=hidden)
set_target_properties(
    nvdscustom_null_factory PROPERTIES LINKER_LANGUAGE CXX LIBRARY_OUTPUT_DIRECTORY
                                                           ${CMAKE_BINARY_DIR}/gst-plugins)

add_library(nvdscustom_missing MODULE customlib_missing.c)
target_compile_options(nvdscustom_missing PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdscustom_missing PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                    ${CMAKE_BINARY_DIR}/gst-plugins)

add_library(nvdscustom_partial MODULE customlib_partial.c)
target_compile_options(nvdscustom_partial PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdscustom_partial PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                    ${CMAKE_BINARY_DIR}/gst-plugins)

add_executable(test_customlib_abi test_customlib_abi.c)
target_include_directories(
    test_customlib_abi PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/videotemplate
                               ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_customlib_abi PRIVATE gstelements_videotemplate nvdsgst_meta
                                                 nvbufsurface PkgConfig::GST ${CMAKE_DL_LIBS})
target_compile_options(test_customlib_abi PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_customlib_abi
    PRIVATE CXX_LIB="$<TARGET_FILE:nvdscustom_cxx_ids>"
            IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>"
            NULL_LIB="$<TARGET_FILE:nvdscustom_null_factory>"
            MISSING_LIB="$<TARGET_FILE:nvdscustom_missing>"
            PARTIAL_LIB="$<TARGET_FILE:nvdscustom_partial>")
set_target_properties(test_customlib_abi PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_customlib_abi nvdscustom_cxx_ids nvdscustom_null_factory nvdscustom_missing
                 nvdscustom_partial nvdscustom_identity)
add_test(NAME nvdsvideotemplate_abi COMMAND test_customlib_abi)
set_tests_properties(nvdsvideotemplate_abi PROPERTIES TIMEOUT 60)

add_library(nvdscustom_cxx_faults MODULE customlib_cxx_faults.cpp)
target_include_directories(
    nvdscustom_cxx_faults PRIVATE ${CMAKE_SOURCE_DIR}/gst-plugins/gst-nvdsvideotemplate/includes
                                  ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvdscustom_cxx_faults PRIVATE PkgConfig::GST)
target_compile_options(nvdscustom_cxx_faults PRIVATE -Wall -Wextra -Werror -fvisibility=hidden)
set_target_properties(
    nvdscustom_cxx_faults PROPERTIES LINKER_LANGUAGE CXX LIBRARY_OUTPUT_DIRECTORY
                                                         ${CMAKE_BINARY_DIR}/gst-plugins)

add_library(nvdscustom_c_nocreate MODULE customlib_c_faults.c)
target_include_directories(nvdscustom_c_nocreate
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/videotemplate)
target_link_libraries(nvdscustom_c_nocreate PRIVATE PkgConfig::GST)
target_compile_definitions(nvdscustom_c_nocreate PRIVATE NO_CREATE=1)
target_compile_options(nvdscustom_c_nocreate PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdscustom_c_nocreate PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                       ${CMAKE_BINARY_DIR}/gst-plugins)

add_library(nvdscustom_c_nullcreate MODULE customlib_c_faults.c)
target_include_directories(nvdscustom_c_nullcreate
                           PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/videotemplate)
target_link_libraries(nvdscustom_c_nullcreate PRIVATE PkgConfig::GST)
target_compile_options(nvdscustom_c_nullcreate PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdscustom_c_nullcreate PROPERTIES LIBRARY_OUTPUT_DIRECTORY
                                                         ${CMAKE_BINARY_DIR}/gst-plugins)

add_executable(test_videotemplate_faults test_videotemplate_faults.c)
target_include_directories(
    test_videotemplate_faults PRIVATE ${CMAKE_SOURCE_DIR}/libs/gstelements/videotemplate
                                      ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_videotemplate_faults PRIVATE gstelements_videotemplate PkgConfig::GST
                                                        ${CMAKE_DL_LIBS})
target_compile_options(test_videotemplate_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(test_videotemplate_faults PRIVATE -Wl,--wrap=gst_nvdsvideotemplate_hip_fill)
target_compile_definitions(
    test_videotemplate_faults
    PRIVATE IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>"
            CXX_FAULT_LIB="$<TARGET_FILE:nvdscustom_cxx_faults>"
            C_NOCREATE_LIB="$<TARGET_FILE:nvdscustom_c_nocreate>"
            C_NULLCREATE_LIB="$<TARGET_FILE:nvdscustom_c_nullcreate>"
            PLUGIN_SO="$<TARGET_FILE:gstnvdsvideotemplate>")
set_target_properties(test_videotemplate_faults PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_videotemplate_faults nvdscustom_identity nvdscustom_cxx_faults
                 nvdscustom_c_nocreate nvdscustom_c_nullcreate gstnvdsvideotemplate)
add_test(NAME nvdsvideotemplate_faults COMMAND test_videotemplate_faults)
set_tests_properties(nvdsvideotemplate_faults PROPERTIES TIMEOUT 60)

add_executable(test_videotemplate_cxx_amd test_videotemplate_cxx_amd.c)
target_include_directories(test_videotemplate_cxx_amd PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_videotemplate_cxx_amd PRIVATE nvdsgst_meta PkgConfig::GST
                                                         ${CMAKE_DL_LIBS})
target_compile_options(test_videotemplate_cxx_amd PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_videotemplate_cxx_amd PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(test_videotemplate_cxx_amd nvdscustom_cxx_ids gstnvdsvideotemplate
                 gstnvvideoconvert gstnvmultistream)
add_test(
    NAME videotemplate_cxx_amd
    COMMAND
        ${CMAKE_CURRENT_SOURCE_DIR}/run_amd.sh $<TARGET_FILE:test_videotemplate_cxx_amd>
        ${CMAKE_BINARY_DIR}/gst-plugins ${CMAKE_SOURCE_DIR}/.. $<TARGET_FILE:nvdscustom_cxx_ids>)
set_tests_properties(
    videotemplate_cxx_amd
    PROPERTIES RUN_SERIAL
               TRUE
               TIMEOUT
               300
               ENVIRONMENT
               "HIP_VISIBLE_DEVICES=0"
               SKIP_REGULAR_EXPRESSION
               "^SKIP")

if(TARGET gstelements_videotemplate_hip)
    add_executable(test_nvdsvideotemplate_gpu test_nvdsvideotemplate_gpu.c)
    target_link_libraries(test_nvdsvideotemplate_gpu PRIVATE gstelements_videotemplate nvbufsurface
                                                             PkgConfig::GST)
    target_compile_options(test_nvdsvideotemplate_gpu PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(
        test_nvdsvideotemplate_gpu PRIVATE __HIP_PLATFORM_AMD__=1
                                           IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>")
    find_path(HIP_INCLUDE_DIR hip/hip_runtime_api.h HINTS /opt/rocm/include)
    if(HIP_INCLUDE_DIR)
        target_include_directories(test_nvdsvideotemplate_gpu PRIVATE ${HIP_INCLUDE_DIR})
    endif()
    add_dependencies(test_nvdsvideotemplate_gpu nvdscustom_identity)
    add_test(NAME nvdsvideotemplate_gpu COMMAND test_nvdsvideotemplate_gpu)
    set_tests_properties(nvdsvideotemplate_gpu PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION
                                                          "^SKIP")
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(
        test_nvdsvideotemplate test_nvdsvideotemplate_gpu
        PROPERTIES LINKER_LANGUAGE CXX HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
