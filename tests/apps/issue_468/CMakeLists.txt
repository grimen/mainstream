# #468 CPU contract; A0 registers this directory in shared tests/CMakeLists.txt.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_468_contract
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME issue_468_open_sample
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_source.py")
add_test(NAME issue_468_amd_acceptance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py")
set_tests_properties(issue_468_amd_acceptance PROPERTIES
    SKIP_REGULAR_EXPRESSION "^SKIP: #468 AMD four-camera MV3DT acceptance" TIMEOUT 120)

option(ISSUE_468_ENABLE_AMD "Register Issue 468 AMD four-camera MV3DT acceptance" OFF)
if(ISSUE_468_ENABLE_AMD)
  if(NOT TARGET deepstream-test5-app OR NOT TARGET nvds_nvdcf)
    message(FATAL_ERROR "ISSUE_468_ENABLE_AMD requires the mainstream src build")
  endif()
  find_package(PkgConfig REQUIRED)
  find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Module)
  pkg_check_modules(GLIB2 REQUIRED IMPORTED_TARGET glib-2.0)
  pkg_check_modules(RDKAFKA REQUIRED IMPORTED_TARGET rdkafka)
  pkg_check_modules(OPENCV5 REQUIRED opencv5)

  add_library(issue468_msgconv_mega MODULE msgconv_mega.c)
  target_link_libraries(issue468_msgconv_mega PRIVATE PkgConfig::GLIB2)
  target_include_directories(issue468_msgconv_mega PRIVATE
    "${CMAKE_SOURCE_DIR}/../includes" "${CMAKE_SOURCE_DIR}/libs/nvmsgconv")
  target_compile_options(issue468_msgconv_mega PRIVATE -Wall -Wextra -Werror)
  set_target_properties(issue468_msgconv_mega PROPERTIES PREFIX ""
    OUTPUT_NAME "libnvds_msgconv_mega")

  add_executable(issue468_pb_selftest pb_selftest.c msgconv_mega.c)
  target_link_libraries(issue468_pb_selftest PRIVATE PkgConfig::GLIB2)
  target_include_directories(issue468_pb_selftest PRIVATE
    "${CMAKE_SOURCE_DIR}/../includes" "${CMAKE_SOURCE_DIR}/libs/nvmsgconv")
  target_compile_options(issue468_pb_selftest PRIVATE -Wall -Wextra -Werror)

  add_library(issue468_detr_parser MODULE detr_parser.cpp)
  target_include_directories(issue468_detr_parser PRIVATE
    "${CMAKE_SOURCE_DIR}/../includes" "${CMAKE_SOURCE_DIR}/libs/gstelements/nvinfer")
  target_compile_options(issue468_detr_parser PRIVATE -Wall -Wextra -Werror
    -Wno-missing-field-initializers -Wno-non-c-typedef-for-linkage)
  set_target_properties(issue468_detr_parser PROPERTIES PREFIX ""
    OUTPUT_NAME "libnvds_infercustomparser_tao" CXX_STANDARD 17)

  Python3_add_library(issue468_cv2 MODULE cv2_capture.cpp)
  target_include_directories(issue468_cv2 PRIVATE ${OPENCV5_INCLUDE_DIRS})
  target_link_libraries(issue468_cv2 PRIVATE opencv_videoio opencv_core)
  target_compile_options(issue468_cv2 PRIVATE -Wall -Wextra -Werror)
  set_target_properties(issue468_cv2 PROPERTIES OUTPUT_NAME "cv2" CXX_STANDARD 17)

  add_executable(issue468_kafka_consume kafka_consume.c)
  target_link_libraries(issue468_kafka_consume PRIVATE PkgConfig::RDKAFKA)
  target_compile_options(issue468_kafka_consume PRIVATE -Wall -Wextra -Werror)

  add_test(NAME issue_468_hardware_acceptance
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd_acceptance.sh"
      "$<TARGET_FILE:deepstream-test5-app>"
      "$<TARGET_FILE:nvds_nvdcf>"
      "${CMAKE_BINARY_DIR}/gst-plugins"
      "$<TARGET_FILE:issue468_msgconv_mega>"
      "$<TARGET_FILE:issue468_detr_parser>"
      "$<TARGET_FILE:issue468_cv2>"
      "$<TARGET_FILE:issue468_kafka_consume>"
      "$<TARGET_FILE:issue468_pb_selftest>")
  set_tests_properties(issue_468_hardware_acceptance PROPERTIES
    TIMEOUT 1800
    RUN_SERIAL TRUE
    LABELS hardware
    ENVIRONMENT "ISSUE468_ENABLE_AMD=1")
endif()
