# CPU contract; A0 registers this directory in shared tests/CMakeLists.txt.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME tracker_3d_multi_view_contract
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME tracker_3d_multi_view_open_sample
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_source.py")
option(TRACKER_3D_MULTI_VIEW_ENABLE_AMD "Register AMD four-camera MV3DT acceptance" OFF)
# The CPU placeholder skips, and fails closed when opted in. With the option ON,
# tracker_3d_multi_view_hardware_acceptance runs the app, so it is not registered.
if(NOT TRACKER_3D_MULTI_VIEW_ENABLE_AMD)
  add_test(NAME tracker_3d_multi_view_amd_acceptance
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
  set_tests_properties(tracker_3d_multi_view_amd_acceptance PROPERTIES
      SKIP_REGULAR_EXPRESSION "^SKIP: AMD four-camera MV3DT acceptance" TIMEOUT 120)
endif()
if(TRACKER_3D_MULTI_VIEW_ENABLE_AMD)
  if(NOT TARGET deepstream-test5-app OR NOT TARGET nvds_nvdcf)
    message(FATAL_ERROR "TRACKER_3D_MULTI_VIEW_ENABLE_AMD requires the mainstream src build")
  endif()
  find_package(PkgConfig REQUIRED)
  find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Module)
  pkg_check_modules(GLIB2 REQUIRED IMPORTED_TARGET glib-2.0)
  pkg_check_modules(RDKAFKA REQUIRED IMPORTED_TARGET rdkafka)
  pkg_check_modules(OPENCV5 REQUIRED opencv5)

  add_library(tracker_3d_multi_view_msgconv_mega MODULE msgconv_mega.c)
  target_link_libraries(tracker_3d_multi_view_msgconv_mega PRIVATE PkgConfig::GLIB2)
  target_include_directories(tracker_3d_multi_view_msgconv_mega PRIVATE
    "${CMAKE_SOURCE_DIR}/../includes" "${CMAKE_SOURCE_DIR}/libs/nvmsgconv")
  target_compile_options(tracker_3d_multi_view_msgconv_mega PRIVATE -Wall -Wextra -Werror)
  set_target_properties(tracker_3d_multi_view_msgconv_mega PROPERTIES PREFIX ""
    OUTPUT_NAME "libnvds_msgconv_mega")

  add_executable(tracker_3d_multi_view_pb_selftest pb_selftest.c msgconv_mega.c)
  target_link_libraries(tracker_3d_multi_view_pb_selftest PRIVATE PkgConfig::GLIB2)
  target_include_directories(tracker_3d_multi_view_pb_selftest PRIVATE
    "${CMAKE_SOURCE_DIR}/../includes" "${CMAKE_SOURCE_DIR}/libs/nvmsgconv")
  target_compile_options(tracker_3d_multi_view_pb_selftest PRIVATE -Wall -Wextra -Werror)

  add_library(tracker_3d_multi_view_detr_parser MODULE detr_parser.cpp)
  target_include_directories(tracker_3d_multi_view_detr_parser PRIVATE
    "${CMAKE_SOURCE_DIR}/../includes" "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer")
  target_compile_options(tracker_3d_multi_view_detr_parser PRIVATE -Wall -Wextra -Werror
    -Wno-missing-field-initializers -Wno-non-c-typedef-for-linkage)
  set_target_properties(tracker_3d_multi_view_detr_parser PROPERTIES PREFIX ""
    OUTPUT_NAME "libnvds_infercustomparser_tao" CXX_STANDARD 17)

  Python3_add_library(tracker_3d_multi_view_cv2 MODULE cv2_capture.cpp)
  target_include_directories(tracker_3d_multi_view_cv2 PRIVATE ${OPENCV5_INCLUDE_DIRS})
  target_link_libraries(tracker_3d_multi_view_cv2 PRIVATE opencv_videoio opencv_core)
  target_compile_options(tracker_3d_multi_view_cv2 PRIVATE -Wall -Wextra -Werror)
  set_target_properties(tracker_3d_multi_view_cv2 PROPERTIES OUTPUT_NAME "cv2" CXX_STANDARD 17)

  add_executable(tracker_3d_multi_view_kafka_consume kafka_consume.c)
  target_link_libraries(tracker_3d_multi_view_kafka_consume PRIVATE PkgConfig::RDKAFKA)
  target_compile_options(tracker_3d_multi_view_kafka_consume PRIVATE -Wall -Wextra -Werror)

  add_test(NAME tracker_3d_multi_view_hardware_acceptance
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh"
      "$<TARGET_FILE:deepstream-test5-app>"
      "$<TARGET_FILE:nvds_nvdcf>"
      "${CMAKE_BINARY_DIR}/gst-plugins"
      "$<TARGET_FILE:tracker_3d_multi_view_msgconv_mega>"
      "$<TARGET_FILE:tracker_3d_multi_view_detr_parser>"
      "$<TARGET_FILE:tracker_3d_multi_view_cv2>"
      "$<TARGET_FILE:tracker_3d_multi_view_kafka_consume>"
      "$<TARGET_FILE:tracker_3d_multi_view_pb_selftest>")
  set_tests_properties(tracker_3d_multi_view_hardware_acceptance PROPERTIES
    TIMEOUT 1800
    RUN_SERIAL TRUE
    LABELS hardware
    ENVIRONMENT "TRACKER_3D_MULTI_VIEW_ENABLE_AMD=1")
endif()
