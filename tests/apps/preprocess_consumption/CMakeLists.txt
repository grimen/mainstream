# Unmodified deepstream-preprocess-test plus the open custom
# preprocess library it names. The sample and the shipped configs stay
# byte-for-byte. Stream-EOS symbols are the test3 stand-in so the binary
# links; tensor evidence comes from nvdspreprocess and nvinfer.
find_package(PkgConfig REQUIRED)
pkg_check_modules(PREPROCESS_CONSUMPTION_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 glib-2.0)
get_filename_component(PREPROCESS_CONSUMPTION_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(PREPROCESS_CONSUMPTION_APP
    "${PREPROCESS_CONSUMPTION_ROOT}/src/apps/sample_apps/deepstream-preprocess-test/deepstream_preprocess_test.cpp")
set(PREPROCESS_CONSUMPTION_CUDA "${PREPROCESS_CONSUMPTION_ROOT}/tests/libs/gstelements/eglsink/stubs")
set(PREPROCESS_CONSUMPTION_PRE "${CMAKE_SOURCE_DIR}/libs/gstelements/nvdspreprocess")

add_library(preprocess_consumption_custom2d MODULE libcustom2d_preprocess.c)
target_include_directories(preprocess_consumption_custom2d PRIVATE "${PREPROCESS_CONSUMPTION_PRE}")
target_compile_options(preprocess_consumption_custom2d PRIVATE -Wall -Wextra -Werror)
set_target_properties(preprocess_consumption_custom2d PROPERTIES
                      PREFIX ""
                      OUTPUT_NAME "libcustom2d_preprocess"
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/preprocess_consumption")

set_source_files_properties("${PREPROCESS_CONSUMPTION_APP}" PROPERTIES COMPILE_FLAGS "-w")
set_source_files_properties("${PREPROCESS_CONSUMPTION_ROOT}/tests/apps/test3_multiuri/gst_nvmessage_standin.c"
                            PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
add_executable(deepstream_preprocess_test_host
               "${PREPROCESS_CONSUMPTION_APP}"
               "${PREPROCESS_CONSUMPTION_CUDA}/cuda_runtime_stub.c"
               "${PREPROCESS_CONSUMPTION_ROOT}/tests/apps/test3_multiuri/gst_nvmessage_standin.c")
target_include_directories(deepstream_preprocess_test_host PRIVATE
                           "${PREPROCESS_CONSUMPTION_CUDA}" "${PREPROCESS_CONSUMPTION_ROOT}/includes")
target_link_libraries(deepstream_preprocess_test_host PRIVATE
                      nvds_meta nvdsgst_meta nvbufsurface PkgConfig::PREPROCESS_CONSUMPTION_GST m)
target_compile_features(deepstream_preprocess_test_host PRIVATE cxx_std_17)
add_dependencies(deepstream_preprocess_test_host preprocess_consumption_custom2d gstnvdspreprocess gstnvinfer
                 gstnvvideoconvert gstnvmultistream gstnvdsosd gstnvmultistreamtiler
                 gstnvv4l2dec gstnveglglessink)

add_test(NAME preprocess_consumption_contract
         COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/test_contract.py")
set_tests_properties(preprocess_consumption_contract PROPERTIES TIMEOUT 60)

add_test(NAME preprocess_consumption_link
         COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/check_link.py"
                 "$<TARGET_FILE:gstnvdspreprocess>"
                 "$<TARGET_FILE:gstnvinfer>"
                 "$<TARGET_FILE:preprocess_consumption_custom2d>")
set_tests_properties(preprocess_consumption_link PROPERTIES TIMEOUT 60
                     DEPENDS "deepstream_preprocess_test_host")

add_test(NAME preprocess_consumption_amd
         COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/run_amd.sh"
                 "$<TARGET_FILE:deepstream_preprocess_test_host>"
                 "$<TARGET_FILE_DIR:gstnvdspreprocess>"
                 "$<TARGET_FILE:preprocess_consumption_custom2d>"
                 "${PREPROCESS_CONSUMPTION_ROOT}")
set_tests_properties(preprocess_consumption_amd PROPERTIES
                     TIMEOUT 900
                     RUN_SERIAL TRUE
                     ENVIRONMENT "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
if(NOT EXISTS "/dev/dri/renderD128")
    set_tests_properties(preprocess_consumption_amd PROPERTIES SKIP_REGULAR_EXPRESSION "(^|\n)SKIP:")
endif()
