# DeepStream NMOS sample live loopback (issue #440). Build the upstream source
# and Makefile unchanged in the binary tree, with mainstream's NMOS and CPU
# CUDA compatibility libraries supplied at the Make command line.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(NMOS_GST REQUIRED gstreamer-1.0 gstreamer-sdp-1.0)
find_program(NMOS_SAMPLE_MAKE NAMES gmake make)
if(NOT NMOS_SAMPLE_MAKE)
  message(FATAL_ERROR "deepstream-nmos sample requires GNU Make")
endif()

set(nmos_sample_source ${CMAKE_SOURCE_DIR}/apps/sample_apps/deepstream-nmos)
set(nmos_sample_binary ${CMAKE_CURRENT_BINARY_DIR}/upstream)
file(MAKE_DIRECTORY ${nmos_sample_binary})
file(GLOB nmos_sample_files CONFIGURE_DEPENDS
     "${nmos_sample_source}/*.c" "${nmos_sample_source}/*.h"
     "${nmos_sample_source}/Makefile")
foreach(sample_file IN LISTS nmos_sample_files)
  get_filename_component(sample_name ${sample_file} NAME)
  configure_file(${sample_file} ${nmos_sample_binary}/${sample_name} COPYONLY)
endforeach()

add_library(nmos_sample_cuda_stub STATIC
            ${CMAKE_SOURCE_DIR}/../tests/libs/gstelements/eglsink/stubs/cuda_runtime_stub.c)
target_include_directories(nmos_sample_cuda_stub PRIVATE
                           ${CMAKE_SOURCE_DIR}/../tests/libs/gstelements/eglsink/stubs)

string(JOIN " " nmos_gst_cflags ${NMOS_GST_CFLAGS})
string(JOIN " " nmos_gst_ldflags ${NMOS_GST_LDFLAGS})
set(nmos_make_cflags
    "-I${CMAKE_SOURCE_DIR}/../includes -I${CMAKE_SOURCE_DIR}/apps/common/includes -I${CMAKE_SOURCE_DIR}/../tests/libs/gstelements/eglsink/stubs -include stdbool.h ${nmos_gst_cflags}")
set(nmos_make_libs
    "${nmos_gst_ldflags} $<TARGET_FILE:nvdsnmos_shared> $<TARGET_FILE:nmos_sample_cuda_stub> -pthread -lrt -Wl,-rpath,$<TARGET_FILE_DIR:nvdsnmos_shared>")
add_custom_command(OUTPUT ${nmos_sample_binary}/deepstream-nmos-app
  COMMAND ${NMOS_SAMPLE_MAKE} -C ${nmos_sample_binary} CUDA_VER=cpu
          "CFLAGS=${nmos_make_cflags}" "LIBS=${nmos_make_libs}"
  DEPENDS ${nmos_sample_files} nvdsnmos_shared nmos_sample_cuda_stub
  VERBATIM)
add_custom_target(deepstream_nmos_sample ALL
                  DEPENDS ${nmos_sample_binary}/deepstream-nmos-app)

add_test(NAME deepstream_nmos_loopback
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_deepstream_nmos.py
                 ${nmos_sample_binary}/deepstream-nmos-app)
set_tests_properties(deepstream_nmos_loopback PROPERTIES TIMEOUT 75 SKIP_RETURN_CODE 77
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
